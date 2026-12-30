// 结果列表小波形的纹理缓存：按每帧预算把波形画成纹理并上传，超量时淘汰最久没用的，滚动时只排队。
// 函数体从 main.cpp 原样搬来；入口说明见 MiniWaveTextureCache.h，释放和失效的几个入口声明在 ModuleUI.h。

#include "MiniWaveTextureCache.h"

#include "AppSettingsStore.h"
#include "AppState.h"
#include "AudioEngine.h"
#include "BackgroundIoPolicy.h"
#include "CoverWallTextureMirrorPolicy.h"
#include "DiagnosticsLogger.h"
#include "MiniWaveformPresentation.h"
#include "MiniWaveformRender.h"
#include "MiniWaveformScheduler.h"
#include "ModuleUI.h"
#include "Theme.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef __APPLE__
#include <OpenGL/gl.h>
#else
#ifdef _WIN32
#ifndef WINGDIAPI
#define WINGDIAPI __declspec(dllimport)
#define ARIS_DEFINED_WINGDIAPI
#endif
#ifndef APIENTRY
#define APIENTRY __stdcall
#define ARIS_DEFINED_APIENTRY
#endif
#endif
#include <GL/gl.h>
#ifdef _WIN32
#ifdef ARIS_DEFINED_APIENTRY
#undef APIENTRY
#undef ARIS_DEFINED_APIENTRY
#endif
#ifdef ARIS_DEFINED_WINGDIAPI
#undef WINGDIAPI
#undef ARIS_DEFINED_WINGDIAPI
#endif
#endif
#endif

// Mini Waveform Texture Cache (GPU-friendly list rendering)

std::unordered_map<std::string, MiniWaveTextureEntry> g_miniWaveTextureCache; // filePath -> texture
MiniWaveformPresentation::DeferredTextureDeletes g_deferredMiniWaveTextureDeletes;
static const size_t kMaxMiniWaveTextures = 250;

// Mini waveform texture upload queue.
MiniWaveformScheduler g_pendingMiniWaveTextureScheduler;
bool g_resultsMiniWaveColumnVisible = true;
bool g_resultsMeterColumnsVisible = false;

void DeleteMiniWaveTexture(GLuint& textureId) {
    if (textureId == 0) return;
    if (g_appState) {
        aura::cover_wall::CullTextureMirrorsMatchingNonCoverTexture(
            g_appState->coverWall, textureId);
    }
    glDeleteTextures(1, &textureId);
    textureId = 0;
}

static void ReleaseMiniWaveTextureResources() {
    for (auto& kv : g_miniWaveTextureCache) {
        auto& tex = kv.second;
        if (tex.textureId != 0) {
            DeleteMiniWaveTexture(tex.textureId);
        }
    }
    g_miniWaveTextureCache.clear();
    g_pendingMiniWaveTextureScheduler.clear();
}

void SetResultsMiniWaveColumnVisible(bool visible) {
    if (g_resultsMiniWaveColumnVisible == visible) return;
    g_resultsMiniWaveColumnVisible = visible;
    if (!visible) {
        ReleaseMiniWaveTextureResources();
    }
}

void SetResultsMeterColumnsVisible(bool visible) {
    g_resultsMeterColumnsVisible = visible;
}

#if AURA_BUILD_DIAGNOSTICS
struct MiniWavePerfStats {
    int textureHits = 0;
    int textureMisses = 0;
    int textureUploads = 0;
    int textureBudgetSkips = 0;
    int textureNotReady = 0;
    double uploadMicros = 0.0;
    double lastFlushTime = 0.0;
};

static MiniWavePerfStats g_miniWavePerf;

void FlushMiniWavePerfDiagnostics() {
    static bool s_wasEnabled = false;
    if (!DiagnosticsLogger::instance().isEnabled()) {
        if (s_wasEnabled) {
            g_miniWavePerf = MiniWavePerfStats{};
            s_wasEnabled = false;
        }
        return;
    }
    s_wasEnabled = true;

    const double now = ImGui::GetTime();
    if ((now - g_miniWavePerf.lastFlushTime) < 1.0) return;

    DIAG_ACTION_FMT("MiniWave",
        "tex hit=%d miss=%d upload=%d budgetSkip=%d notReady=%d uploadUs=%.2f pendingTex=%zu",
        g_miniWavePerf.textureHits,
        g_miniWavePerf.textureMisses,
        g_miniWavePerf.textureUploads,
        g_miniWavePerf.textureBudgetSkips,
        g_miniWavePerf.textureNotReady,
        g_miniWavePerf.uploadMicros,
        g_pendingMiniWaveTextureScheduler.pendingCount());

    const double lastFlushTime = now;
    g_miniWavePerf = MiniWavePerfStats{};
    g_miniWavePerf.lastFlushTime = lastFlushTime;
}
#else
void FlushMiniWavePerfDiagnostics() {}
#endif

// 最近一次滚动/输入时间
double g_lastScrollOrInputTime = 0.0;

// --- mini 波形渐进加载调度参数 ---
// 目标：滚动时也允许少量上传，停滚后更快补齐，避免"一整片空白等一下才出来"
static constexpr double kMiniWaveBusyUploadDelaySec = 0.06;   // 原来 0.25 太长
static constexpr int kMiniWaveUploadsPerFrameBusy = 3;        // 滚动中每帧允许补 3 个
static constexpr int kMiniWaveUploadsPerFrameIdle = 6;        // 停滚后每帧补 6 个

static void TrimMiniWaveTextureCacheIfNeeded() {
    if (g_miniWaveTextureCache.size() <= kMaxMiniWaveTextures) return;
    while (g_miniWaveTextureCache.size() > kMaxMiniWaveTextures) {
        auto oldestIt = g_miniWaveTextureCache.end();
        for (auto it = g_miniWaveTextureCache.begin(); it != g_miniWaveTextureCache.end(); ++it) {
            if (!it->second.hasTexture) continue;
            if (oldestIt == g_miniWaveTextureCache.end() || it->second.lastUsedFrame < oldestIt->second.lastUsedFrame) {
                oldestIt = it;
            }
        }
        if (oldestIt == g_miniWaveTextureCache.end()) break;
        if (oldestIt->second.textureId != 0) {
            DeleteMiniWaveTexture(oldestIt->second.textureId);
        }
        g_miniWaveTextureCache.erase(oldestIt);
    }
}

bool HasCompatibleMiniWaveTexture(const std::string& path, int targetW, int targetH, uint64_t frame)
{
    auto cacheIt = g_miniWaveTextureCache.find(path);
    if (cacheIt == g_miniWaveTextureCache.end() || !cacheIt->second.hasTexture)
    {
        return false;
    }

    if (std::abs(cacheIt->second.width - targetW) > 4)
    {
        return false;
    }

    if (std::abs(cacheIt->second.height - targetH) > 4)
    {
        return false;
    }

    cacheIt->second.lastUsedFrame = frame;
    return true;
}

bool GetRetainedMiniWaveTexture(const std::string& path, MiniWaveTextureEntry& outTex) {
    auto it = g_miniWaveTextureCache.find(path);
    if (it == g_miniWaveTextureCache.end() || !it->second.hasTexture || it->second.textureId == 0)
        return false;
    it->second.lastUsedFrame = (uint64_t)ImGui::GetFrameCount();
    outTex = it->second;
    return true;
}

bool EnsureMiniWaveTextureLoaded(const std::string& filePath, const WaveformData& wf, MiniWaveTextureEntry& outTex, int targetW, int targetH, bool bypassFrameBudget) {

    static uint64_t s_lastFrame = 0;
    static auto s_frameStartTime = std::chrono::steady_clock::now();
    uint64_t currentFrame = ImGui::GetFrameCount();
#if AURA_BUILD_DIAGNOSTICS
    const bool miniWaveDiagEnabled = DiagnosticsLogger::instance().isEnabled();
#endif

    // Limit work by elapsed time rather than by item count.
    // 每帧允许波形上传占用最多 0.8ms，这能让波形出现速度提升 300%，且不掉帧
    if (s_lastFrame != currentFrame) {
        s_lastFrame = currentFrame;
        s_frameStartTime = std::chrono::steady_clock::now();
    }

    MiniWaveTextureEntry staleTexture;
    bool hasStaleTexture = false;
    auto cacheIt = g_miniWaveTextureCache.find(filePath);
    if (cacheIt != g_miniWaveTextureCache.end() && cacheIt->second.hasTexture) {
        int cachedW = cacheIt->second.width;
        int cachedH = cacheIt->second.height;
        if (std::abs(cachedW - targetW) <= 4 && std::abs(cachedH - targetH) <= 4) {
            cacheIt->second.lastUsedFrame = currentFrame;
            outTex = cacheIt->second;
#if AURA_BUILD_DIAGNOSTICS
            if (miniWaveDiagEnabled) g_miniWavePerf.textureHits++;
#endif
            return true;
        }
        // Keep the last valid texture on screen until its replacement is fully
        // uploaded. Deleting here creates a visible blank frame whenever the
        // current frame has exhausted its upload budget.
        staleTexture = cacheIt->second;
        hasStaleTexture = staleTexture.textureId != 0;
        cacheIt->second.lastUsedFrame = currentFrame;
        staleTexture.lastUsedFrame = currentFrame;
        if (!bypassFrameBudget) {
            g_pendingMiniWaveTextureScheduler.scheduleFrontCoalescedByPath(
                filePath, targetW, targetH);
            g_pendingMiniWaveTextureScheduler.trimBackExcess(
                kMaxPendingMiniWaveTextures);
        }
    }

    // 3b：滚动中不创建纹理，只入队待补，停滚后再做

    if (!bypassFrameBudget) {
        auto now = std::chrono::steady_clock::now();
        double elapsedUs = std::chrono::duration<double, std::micro>(now - s_frameStartTime).count();
        if (elapsedUs > 800.0) {
#if AURA_BUILD_DIAGNOSTICS
            if (miniWaveDiagEnabled) g_miniWavePerf.textureBudgetSkips++;
#endif
            if (hasStaleTexture) {
                staleTexture.lastUsedFrame = currentFrame;
                outTex = staleTexture;
                return true;
            }
            return false;
        }
    }
    if (filePath.empty() || !wf.isReady || wf.peaks.empty()) {
#if AURA_BUILD_DIAGNOSTICS
        if (miniWaveDiagEnabled) g_miniWavePerf.textureNotReady++;
#endif
        if (hasStaleTexture) {
            staleTexture.lastUsedFrame = currentFrame;
            outTex = staleTexture;
            return true;
        }
        return false;
    }
    if (wf.peaks.size() <= 2) {
        bool allZero = true;
        for (float v : wf.peaks) { if (v != 0.0f) { allZero = false; break; } }
        if (allZero) {
#if AURA_BUILD_DIAGNOSTICS
            if (miniWaveDiagEnabled) g_miniWavePerf.textureNotReady++;
#endif
            return false;
        }
    }

#if AURA_BUILD_DIAGNOSTICS
    std::chrono::steady_clock::time_point uploadStart;
    if (miniWaveDiagEnabled) {
        g_miniWavePerf.textureMisses++;
        uploadStart = std::chrono::steady_clock::now();
    }
#endif

    // Render at native resolution to keep CPU pixel fill within budget.
    int w = std::clamp(targetW, 50, 1000);
    int h = std::clamp(targetH, 24, 128);
    std::vector<uint8_t> pixels((size_t)w * (size_t)h * 4, 0);

    auto putPixel = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || x >= w || y < 0 || y >= h) return;
        size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 4;
        pixels[idx + 0] = r;
        pixels[idx + 1] = g;
        pixels[idx + 2] = b;
        pixels[idx + 3] = a;
    };

    int miniCh = wf.numChannels;
    if (miniCh < 1) miniCh = wf.isStereo ? 2 : 1;
    bool stereo = (miniCh >= 2);
    int frameCount = (int)wf.peaks.size() / miniCh;
    if (frameCount <= 0) frameCount = (int)wf.peaks.size();

    uint8_t waveR = (g_miniWaveColor >> 0) & 0xFF;
    uint8_t waveG = (g_miniWaveColor >> 8) & 0xFF;
    uint8_t waveB = (g_miniWaveColor >> 16) & 0xFF;
    const uint8_t waveA = 180;
    uint8_t rmsR = (g_waveformRmsColor >> 0) & 0xFF;
    uint8_t rmsG = (g_waveformRmsColor >> 8) & 0xFF;
    uint8_t rmsB = (g_waveformRmsColor >> 16) & 0xFF;
    const uint8_t rmsA = 150;
    const uint8_t peakOutlineA = 85;
    const bool hasMinPeaks = wf.minPeaks.size() == wf.peaks.size();
    const bool useRmsBodyStyle = g_miniWaveformRmsBodyStyle &&
                                 wf.rms.size() == wf.peaks.size();

    auto renderChannel = [&](int cy, int maxAmplitude, bool isRight) {
        for (int px = 0; px < w; px++) {
            // 找出这个像素列覆盖了哪些真实音频采样帧
            float fStart = (float)px / w * frameCount;
            float fEnd = (float)(px + 1) / w * frameCount;
            int iS = std::clamp((int)fStart, 0, frameCount - 1);
            int iE = std::clamp((int)std::ceil(fEnd), iS + 1, frameCount);

            // 在这个时间切片内，提取绝对最大值（保住瞬态 Attack！）
            float maxP = 0.0f;
            float minP = 0.0f;
            float rmsP = 0.0f;
            for (int f = iS; f < iE; ++f) {
                int ch = (stereo && isRight) ? 1 : 0;
                int idx = std::clamp(f * miniCh + ch, 0, (int)wf.peaks.size() - 1);
                maxP = (std::max)(maxP, std::max(0.0f, wf.peaks[idx]));
                const float minCandidate = hasMinPeaks ? wf.minPeaks[idx] : -std::fabs(wf.peaks[idx]);
                minP = (std::min)(minP, std::min(0.0f, minCandidate));
                if (useRmsBodyStyle) {
                    rmsP = (std::max)(rmsP, std::fabs(wf.rms[idx]));
                }
            }

            const float visiblePeak = (std::max)(maxP, std::fabs(minP));

            if (visiblePeak < 0.001f) {
                // 静音/极弱片段：只画中心 1px 细线，低透明度
                uint8_t silenceA = 35;
                putPixel(px, cy, waveR, waveG, waveB, silenceA);
            } else {
                // 有声片段：绘制实心垂直线
                const MiniWaveRender::Span peakSpan =
                    MiniWaveRender::EnvelopeSpan(minP, maxP, (float)cy, (float)maxAmplitude);
                if (useRmsBodyStyle && rmsP > 0.0005f) {
                    const MiniWaveRender::Span rmsSpan =
                        MiniWaveRender::EnvelopeSpan(-rmsP, rmsP, (float)cy, (float)maxAmplitude);
                    int bodyY0 = std::clamp((int)std::floor(rmsSpan.top), 0, h - 1);
                    int bodyY1 = std::clamp((int)std::ceil(rmsSpan.bottom), 0, h);
                    for (int y = bodyY0; y < bodyY1; y++) {
                        const float coverage = MiniWaveRender::VerticalCoverage(y, rmsSpan.top, rmsSpan.bottom);
                        if (coverage <= 0.0f) continue;
                        const uint8_t alpha =
                            (uint8_t)std::clamp((int)std::lround(coverage * rmsA), 0, 255);
                        putPixel(px, y, rmsR, rmsG, rmsB, alpha);
                    }
                    const int peakTopRow = std::clamp((int)std::floor(peakSpan.top), 0, h - 1);
                    const int peakBottomRow = std::clamp((int)std::ceil(peakSpan.bottom) - 1, 0, h - 1);
                    const float topCoverage =
                        MiniWaveRender::VerticalCoverage(peakTopRow, peakSpan.top, peakSpan.bottom);
                    if (topCoverage > 0.0f) {
                        const uint8_t alpha =
                            (uint8_t)std::clamp((int)std::lround(topCoverage * peakOutlineA), 0, 255);
                        putPixel(px, peakTopRow, waveR, waveG, waveB, alpha);
                    }
                    const float bottomCoverage =
                        MiniWaveRender::VerticalCoverage(peakBottomRow, peakSpan.top, peakSpan.bottom);
                    if (bottomCoverage > 0.0f && peakBottomRow != peakTopRow) {
                        const uint8_t alpha =
                            (uint8_t)std::clamp((int)std::lround(bottomCoverage * peakOutlineA), 0, 255);
                        putPixel(px, peakBottomRow, waveR, waveG, waveB, alpha);
                    }
                } else {
                    int y0 = std::clamp((int)std::floor(peakSpan.top), 0, h - 1);
                    int y1 = std::clamp((int)std::ceil(peakSpan.bottom), 0, h);
                    for (int y = y0; y < y1; y++) {
                        const float coverage = MiniWaveRender::VerticalCoverage(y, peakSpan.top, peakSpan.bottom);
                        if (coverage <= 0.0f) continue;
                        const uint8_t alpha =
                            (uint8_t)std::clamp((int)std::lround(coverage * waveA), 0, 255);
                        putPixel(px, y, waveR, waveG, waveB, alpha);
                    }
                }
            }
        }
    };

    if (!stereo) {
        renderChannel(h / 2, h / 2, false);
    } else {
        int padV = std::max(2, (int)std::round(h * 0.17f));
        int chH  = (h - padV * 2) / 2;
        if (chH < 1) chH = 1;
        int cL = padV + chH / 2;
        int cR = padV + chH + chH / 2;
        renderChannel(cL, chH / 2, false); // L centered
        renderChannel(cR, chH / 2, true);  // R centered, touching L
    }

    MiniWaveTextureEntry tex;
    glGenTextures(1, &tex.textureId);
    if (tex.textureId == 0) {
        if (hasStaleTexture) {
            staleTexture.lastUsedFrame = currentFrame;
            outTex = staleTexture;
            return true;
        }
        return false;
    }
    if (tex.textureId != 0) {
        if (g_appState) {
            aura::cover_wall::CullTextureMirrorsMatchingNonCoverTexture(
                g_appState->coverWall, tex.textureId);
        }
    }
    glBindTexture(GL_TEXTURE_2D, tex.textureId);
    // The CPU fallback draws discrete one-pixel bins. Preserve those bins after
    // upload as well; linear filtering blurs textures whose table cells land on
    // fractional screen coordinates, making adjacent rows look inconsistent.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    if (hasStaleTexture) {
        DeleteMiniWaveTexture(staleTexture.textureId);
    }
#if AURA_BUILD_DIAGNOSTICS
    if (miniWaveDiagEnabled) {
        g_miniWavePerf.textureUploads++;
        g_miniWavePerf.uploadMicros += std::chrono::duration<double, std::micro>(
            std::chrono::steady_clock::now() - uploadStart).count();
    }
#endif
    tex.width = targetW;
    tex.height = targetH;
    tex.hasTexture = true;
    tex.lastUsedFrame = currentFrame;

    g_miniWaveTextureCache[filePath] = tex;
    TrimMiniWaveTextureCacheIfNeeded();
    outTex = tex;
    return true;
}

// 3b：停滚后每帧最多补 2 个 mini 纹理；波形未 ready 时放回队列末尾，避免占位残留过久
void ProcessPendingMiniWaveTextures(AppState& state) {
    if (!g_resultsMiniWaveColumnVisible) {
        ReleaseMiniWaveTextureResources();
        return;
    }

    const double dtSinceInput = ImGui::GetTime() - g_lastScrollOrInputTime;

    // 刚发生滚动/输入的极短时间内，仍然让主线程喘口气
    if (dtSinceInput < 0.02) return;

    const bool coverBusy =
        state.coverWall.entriesInFlight ||
        state.coverWall.foldersInFlight ||
        state.coverWall.preloadInFlight;
    const bool playbackSensitive =
        ShouldThrottleMiniUploadsForPlayback(state.audioEngine.isPlaying());

    // 滚动中少量补，停下来后快速补齐
    int maxUploadsThisFrame = kMiniWaveUploadsPerFrameIdle;
    int budgetMicros = 1600;
    int uploadStartReserveMicros = 900;
    if (dtSinceInput < kMiniWaveBusyUploadDelaySec) {
        maxUploadsThisFrame = kMiniWaveUploadsPerFrameBusy;
        budgetMicros = 450;
        uploadStartReserveMicros = 420;
    }
    if (coverBusy) {
        maxUploadsThisFrame = 1;
        budgetMicros = 450;
        uploadStartReserveMicros = 420;
    }
    if (playbackSensitive) {
        maxUploadsThisFrame = (std::min)(maxUploadsThisFrame, 1);
        budgetMicros = (std::min)(budgetMicros, 300);
        uploadStartReserveMicros = (std::min)(uploadStartReserveMicros, 240);
    }

    int done = 0;
    size_t tried = 0;
    const size_t maxTry = g_pendingMiniWaveTextureScheduler.pendingCount();
    const auto uploadLoopStart = std::chrono::steady_clock::now();
    auto elapsedMicros = [&]() -> int64_t {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - uploadLoopStart).count();
    };

    while (done < maxUploadsThisFrame && tried < maxTry) {
        if (elapsedMicros() >= budgetMicros) break;

        MiniWaveformTextureKey key;
        if (!g_pendingMiniWaveTextureScheduler.popNext(key)) break;
        tried++;

        if (HasCompatibleMiniWaveTexture(key.path, key.width, key.height, ImGui::GetFrameCount())) {
#if AURA_BUILD_DIAGNOSTICS
            if (DiagnosticsLogger::instance().isEnabled()) g_miniWavePerf.textureHits++;
#endif
            continue;
        }

        auto it = state.waveformCache.find(key.path);
        if (it == state.waveformCache.end() || !it->second.isReady) {
#if AURA_BUILD_DIAGNOSTICS
            if (DiagnosticsLogger::instance().isEnabled()) g_miniWavePerf.textureNotReady++;
#endif
            g_pendingMiniWaveTextureScheduler.scheduleBackIfPathAbsent(key.path, key.width, key.height);
            g_pendingMiniWaveTextureScheduler.trimBackExcess(kMaxPendingMiniWaveTextures);
            continue;
        }

        if (elapsedMicros() + uploadStartReserveMicros > budgetMicros) {
#if AURA_BUILD_DIAGNOSTICS
            if (DiagnosticsLogger::instance().isEnabled()) g_miniWavePerf.textureBudgetSkips++;
#endif
            g_pendingMiniWaveTextureScheduler.scheduleBackIfPathAbsent(key.path, key.width, key.height);
            g_pendingMiniWaveTextureScheduler.trimBackExcess(kMaxPendingMiniWaveTextures);
            break;
        }

        MiniWaveTextureEntry tex;
        if (EnsureMiniWaveTextureLoaded(key.path, it->second, tex, key.width, key.height, /*bypassFrameBudget=*/true)) {
            done++;
            if (elapsedMicros() > budgetMicros) break;
        } else {
#if AURA_BUILD_DIAGNOSTICS
            if (DiagnosticsLogger::instance().isEnabled()) g_miniWavePerf.textureBudgetSkips++;
#endif
            g_pendingMiniWaveTextureScheduler.scheduleBackIfPathAbsent(key.path, key.width, key.height);
            g_pendingMiniWaveTextureScheduler.trimBackExcess(kMaxPendingMiniWaveTextures);
            break;
        }
    }
}

// 4b：释放被 MemoryBudget 淘汰的 waveform 条目（供 main 与 WindowsMain 统一释放）
// A waveform rebuild does not stop this: stored minis are still read for the
// visible rows; a row with nothing stored waits for the rebuild instead of
// decoding on its own (AppState::holdVisibleMiniMissForRebuild).
void ScheduleMiniWaveformRequestsForRange(AppState& state, int displayStart, int displayEnd) {
    if (state.dbSwitchSettleFramesRemaining > 0) return;
    if (!g_resultsMiniWaveColumnVisible && !g_resultsMeterColumnsVisible) return;

    // During a rebuild the bounded visible-row queue only reads stored minis.
    // Do not postpone those reads until scrolling stops.
    if (!state.waveformRebuildActive &&
        ImGui::GetTime() - g_lastScrollOrInputTime < 0.04) {
        return;
    }

    const int resultCount = (int)state.searchResults.size();
    if (resultCount <= 0) return;

    const int visibleStart = std::clamp(displayStart, 0, resultCount);
    const int visibleEnd = std::clamp(displayEnd, visibleStart, resultCount);
    if (visibleStart >= visibleEnd) return;

    auto scheduleIfNeeded = [&](int idx) {
        const auto& record = state.searchResults[idx];
        if (record.filePath.empty()) return;
        state.visibleFilePaths.insert(record.filePath);
        auto cacheIt = state.waveformCache.find(record.filePath);
        if (cacheIt != state.waveformCache.end()) {
            if (!cacheIt->second.isReady) return;
            const bool needsMeterBackfill =
                g_resultsMeterColumnsVisible &&
                (!cacheIt->second.hasTrueRms || !cacheIt->second.hasLoudnessData);
            if (!needsMeterBackfill) return;
        }
        if (state.waveformFailed.find(record.filePath) != state.waveformFailed.end()) return;

        state.addPendingWaveform(record.filePath, true);
    };

    constexpr int kLookaheadRows = 10;
    const int beforeStart = (std::max)(0, visibleStart - kLookaheadRows);
    for (int i = beforeStart; i < visibleStart; ++i) {
        scheduleIfNeeded(i);
    }

    const int afterEnd = (std::min)(resultCount, visibleEnd + kLookaheadRows);
    for (int i = visibleEnd; i < afterEnd; ++i) {
        scheduleIfNeeded(i);
    }

    // AppState waveform requests are popped LIFO; enqueue visible rows last
    // so the worker receives on-screen work before lookahead.
    for (int i = visibleStart; i < visibleEnd; ++i) {
        scheduleIfNeeded(i);
    }
}

void InvalidateMiniWaveTextureForPath(const std::string& key) {
    auto texIt = g_miniWaveTextureCache.find(key);
    if (texIt != g_miniWaveTextureCache.end()) {
        if (texIt->second.textureId != 0)
            DeleteMiniWaveTexture(texIt->second.textureId);
        g_miniWaveTextureCache.erase(texIt);
    }
}

void InvalidateMiniWaveTextureAfterFrame(const std::string& key) {
    auto texIt = g_miniWaveTextureCache.find(key);
    if (texIt == g_miniWaveTextureCache.end()) return;
    g_deferredMiniWaveTextureDeletes.Queue(texIt->second.textureId);
    g_miniWaveTextureCache.erase(texIt);
}

void FlushDeferredMiniWaveTextureDeletes() {
    g_deferredMiniWaveTextureDeletes.Flush([](GLuint id) {
        DeleteMiniWaveTexture(id);
    });
}

void ReleaseWaveformEvictedEntry(AppState& state, const std::string& key,
                                 MiniWaveformPresentation::Removal removal) {
    state.waveformCache.erase(key);
    state.waveformFailed.erase(key);
    if (!MiniWaveformPresentation::RetainTextureAfterRemoval(removal))
        InvalidateMiniWaveTextureForPath(key);
}
