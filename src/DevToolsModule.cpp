#include "DevToolsModule.h"

#if AURA_BUILD_DIAGNOSTICS

#include "DiagnosticsLogger.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

// ---- Frame-phase profiling state ----
//
// Phase brackets nest (e.g. RenderUI > RenderUI.Artwork.Grid). We keep a
// fixed-depth stack so every phase (inclusive of its children) gets timed,
// and a fixed-size record of all completed phases this frame so spike
// reports can show the top-N by duration rather than just one slot.
static constexpr int kPhaseStackMax = 16;
static constexpr int kPhaseRecordMax = 64;
struct PhaseFrame {
    const char* name;
    std::chrono::steady_clock::time_point start;
};
struct PhaseRecord {
    const char* name;
    float ms;
    int depth = 0;  // 0 = top-level phase of the frame
};
static PhaseFrame s_phaseStack[kPhaseStackMax];
static int s_phaseStackDepth = 0;
static PhaseRecord s_phaseRecords[kPhaseRecordMax];
static int s_phaseRecordCount = 0;
static const char* s_slowestPhase = nullptr;
static float s_slowestPhaseMs = 0.0f;

void DevTools_BeginFramePhase(const char* phaseName) {
    if (!DiagnosticsLogger::instance().isEnabled()) return;
    if (s_phaseStackDepth >= kPhaseStackMax) return;  // overflow guard
    s_phaseStack[s_phaseStackDepth].name = phaseName;
    s_phaseStack[s_phaseStackDepth].start = std::chrono::steady_clock::now();
    ++s_phaseStackDepth;
}

void DevTools_EndFramePhase() {
    if (s_phaseStackDepth <= 0) return;
    --s_phaseStackDepth;
    const PhaseFrame& f = s_phaseStack[s_phaseStackDepth];
    float ms = std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - f.start).count();
    if (ms > s_slowestPhaseMs) {
        s_slowestPhaseMs = ms;
        s_slowestPhase = f.name;
    }
    if (s_phaseRecordCount < kPhaseRecordMax) {
        s_phaseRecords[s_phaseRecordCount].name = f.name;
        s_phaseRecords[s_phaseRecordCount].ms = ms;
        s_phaseRecords[s_phaseRecordCount].depth = s_phaseStackDepth;
        ++s_phaseRecordCount;
    }
}

void DevTools_ResetFramePhases() {
    s_slowestPhaseMs = 0.0f;
    s_slowestPhase = nullptr;
    s_phaseStackDepth = 0;
    s_phaseRecordCount = 0;
}

// Internal: snapshot the top-N completed phases by ms, used by LogFrameSpike.
// Returns count written (0..outMax).
static int DevTools_SnapshotTopPhases(PhaseRecord* out, int outMax) {
    int n = (s_phaseRecordCount < outMax) ? s_phaseRecordCount : outMax;
    // Copy then partial-sort by descending ms.
    for (int i = 0; i < s_phaseRecordCount && i < kPhaseRecordMax; ++i) {
        if (i < outMax) {
            out[i] = s_phaseRecords[i];
        } else {
            // Replace smallest in `out` if larger
            int smallestIdx = 0;
            for (int k = 1; k < outMax; ++k) {
                if (out[k].ms < out[smallestIdx].ms) smallestIdx = k;
            }
            if (s_phaseRecords[i].ms > out[smallestIdx].ms) {
                out[smallestIdx] = s_phaseRecords[i];
            }
        }
    }
    // Sort `out[0..n)` descending by ms (n <= outMax small, simple insertion sort).
    for (int i = 1; i < n; ++i) {
        PhaseRecord key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].ms < key.ms) {
            out[j + 1] = out[j];
            --j;
        }
        out[j + 1] = key;
    }
    return n;
}

void DevTools_TickFrame(bool diagnosticModeEnabled) {
    auto& diag = DiagnosticsLogger::instance();
    diag.setEnabled(diagnosticModeEnabled);
    diag.tickFrame();
}

// A frame that loses this much wall time is a real stall. Deliberate frame
// pacing is subtracted before the comparison, so a 250 ms idle sleep is not a
// stall while a 600 ms freeze that happened to share the interval still is.
static constexpr float kUiStallThresholdMs = 100.0f;
static constexpr int kUiStallPhaseReports = 4;
static constexpr float kUiStallPhaseMinReportMs = 10.0f;

// Records one stall with the phases that consumed it. Phase rows use a stable
// "StallPhase <name>" detail so the diagnostic bundle can export a bounded
// phase token plus its duration; the summary action is for the local log only.
static void ReportUiStall(float stallMs) {
    auto& diag = DiagnosticsLogger::instance();
    diag.logMetric("Pointer", "UiStallMs", (double)stallMs);

    float accountedMs = 0.0f;
    for (int i = 0; i < s_phaseRecordCount; ++i) {
        if (s_phaseRecords[i].depth == 0) accountedMs += s_phaseRecords[i].ms;
    }
    // Time spent in the message pump, present, or an OS call has no phase of its
    // own. Keeping it explicit stops a phase-free freeze from looking cheap.
    diag.logMetric("Pointer", "UiStallOutsideFrameMs", (double)(std::max)(0.0f, stallMs - accountedMs));

    PhaseRecord top[kUiStallPhaseReports];
    const int count = DevTools_SnapshotTopPhases(top, kUiStallPhaseReports);
    char detail[128];
    char summary[256];
    int summaryLength = std::snprintf(summary, sizeof(summary), "UiStall %.1fms", (double)stallMs);
    for (int i = 0; i < count; ++i) {
        if (top[i].ms < kUiStallPhaseMinReportMs) continue;
        const char* name = top[i].name ? top[i].name : "Unknown";
        std::snprintf(detail, sizeof(detail), "StallPhase %s", name);
        diag.logPerformance("Pointer", detail, (double)top[i].ms);
        if (summaryLength > 0 && summaryLength < (int)sizeof(summary)) {
            const int remaining = (int)sizeof(summary) - summaryLength;
            const int added = std::snprintf(summary + summaryLength, (size_t)remaining,
                                            " %s=%.1f", name, (double)top[i].ms);
            if (added > 0) summaryLength += (std::min)(added, remaining - 1);
        }
    }
    diag.logAction("Pointer", summary);
}

void DevTools_LogFrameSpike(float deltaTimeSec, float intentionalSleepMs,
                            bool intervalSpannedHiddenWindow) {
    if (!DiagnosticsLogger::instance().isEnabled()) return;
    // 聚合：按 1 秒窗口上报该窗口内最大帧时间，避免每帧写一条导致在线日志「指针」来回跳动
    using namespace std::chrono;
    static float s_spikeMaxMs = 0.0f;
    static PhaseRecord s_spikeTop[3] = {};
    static int s_spikeTopCount = 0;
    static steady_clock::time_point s_windowStart;
    static bool s_windowInitialized = false;
    const auto now = steady_clock::now();
    if (!s_windowInitialized) {
        s_windowStart = now;
        s_windowInitialized = true;
    }
    const float totalMs = (std::max)(0.0f, deltaTimeSec * 1000.0f);
    // A minimized or hidden window stops presenting but keeps its wall clock;
    // the restore frame would otherwise look like one huge freeze.
    const float stallMs = intervalSpannedHiddenWindow
        ? 0.0f
        : (std::max)(0.0f, totalMs - (std::max)(0.0f, intentionalSleepMs));
    if (stallMs > 0.033f * 1000.0f) {
        if (stallMs > s_spikeMaxMs) {
            s_spikeMaxMs = stallMs;
            // Capture the top-3 slowest phases from the previous frame.
            s_spikeTopCount = DevTools_SnapshotTopPhases(s_spikeTop, 3);
        }
    }
    if (stallMs >= kUiStallThresholdMs) ReportUiStall(stallMs);
    if (duration_cast<milliseconds>(now - s_windowStart).count() >= 1000) {
        if (s_spikeMaxMs > 0.0f) {
            DiagnosticsLogger::instance().logMetric("Pointer", "FrameSpikeMs", (double)s_spikeMaxMs);
            if (s_spikeTopCount > 0) {
                char buf[256];
                int written = snprintf(buf, sizeof(buf), "TopPhases:");
                for (int i = 0; i < s_spikeTopCount && written < (int)sizeof(buf) - 1; ++i) {
                    const char* nm = s_spikeTop[i].name ? s_spikeTop[i].name : "<null>";
                    written += snprintf(buf + written, sizeof(buf) - written,
                                        " %s=%.1fms", nm, (double)s_spikeTop[i].ms);
                }
                DiagnosticsLogger::instance().logAction("Pointer", buf);
            }
        }
        s_spikeMaxMs = 0.0f;
        s_spikeTopCount = 0;
        s_windowStart = now;
    }
}

void DevTools_LogCoverUploadMs(double elapsedMs) {
    if (!DiagnosticsLogger::instance().isEnabled()) return;
    if (elapsedMs >= 2.0)
        DiagnosticsLogger::instance().logPerformance("Cover", "PumpCoverTextureUploads", elapsedMs);
}

void DevTools_LogCoverPrimingMs(double elapsedMs) {
    if (!DiagnosticsLogger::instance().isEnabled()) return;
    if (elapsedMs >= 2.0)
        DiagnosticsLogger::instance().logPerformance("Cover", "PumpDeferredCoverPriming", elapsedMs);
}

bool DevTools_RunStallTraceProbe(int ms) {
    if (ms <= 0 || !DiagnosticsLogger::instance().isEnabled()) return false;
    DevTools_BeginFramePhase("QaStallProbe");
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    DevTools_EndFramePhase();
    DiagnosticsLogger::instance().logAction("QA", "StallTraceProbe");
    return true;
}

void DevTools_SetEnabled(bool on) {
    DiagnosticsLogger::instance().setEnabled(on);
}

bool DevTools_IsEnabled() {
    return DiagnosticsLogger::instance().isEnabled();
}

void DevTools_LogFrameFps(float fps) {
    if (DiagnosticsLogger::instance().isEnabled())
        DiagnosticsLogger::instance().logMetric("Frame", "FPS", (double)fps);
}

void DevTools_LogMemoryMb(double mb) {
    if (DiagnosticsLogger::instance().isEnabled())
        DiagnosticsLogger::instance().logMetric("Memory", "WorkingSetMB", mb);
}

void DevTools_LogWebViewRpcMs(double elapsedMs) {
    if (DiagnosticsLogger::instance().isEnabled())
        DiagnosticsLogger::instance().logPerformance("WebView", "RPC_RoundTrip", elapsedMs);
}

void DevTools_LogWebViewFrameOverheadMs(double ms) {
    if (DiagnosticsLogger::instance().isEnabled())
        DiagnosticsLogger::instance().logPerformance("WebView", "FrameOverhead", ms);
}

#endif // AURA_BUILD_DIAGNOSTICS
