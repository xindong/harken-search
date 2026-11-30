#pragma once

// App-layer half of the local scan failure reports.
//
// Two scan owners commit a finished scan: the UI thread in main.cpp and the
// Windows isolation test path in WindowsMain.cpp. They already share the same
// aggregation, so the report is built and stored in one place here instead of
// being written twice with drifting rules.

#include "AppState.h"
#include "DiagnosticsLogger.h"
#include "ScanFailureHistory.h"
#include "platform/system.h"

#include <string>
#include <vector>

namespace HarkenSearch {

// Stores the failures of the scan that just finished and reports the outcome to
// diagnostics. A scan without failures writes nothing. Returns the stored
// report identity, or an empty string when nothing was written.
//
// One task never writes two reports: whichever owner commits first records it,
// a second commit of the same generation is ignored.
inline std::string RecordScanFailureHistory(
    AppState& state,
    int discovered, int succeeded, int skipped, int failed, int unreachable, bool fatal,
    const std::vector<std::string>& messages, const std::vector<int>& messageCounts,
    const ScanFailureCategoryCounts& categoryCounts) {
    if (failed <= 0 && !fatal) return {};
    static std::atomic<uint64_t> recordedGeneration{0};
    const uint64_t generation = state.scanTaskGeneration.load(std::memory_order_acquire);
    if (generation != 0 && recordedGeneration.exchange(generation, std::memory_order_acq_rel) == generation) {
        return {};
    }
    ScanFailureReportInput input;
    input.folders = state.lastScannedFolders;
    input.discovered = discovered;
    input.succeeded = succeeded;
    input.skipped = skipped;
    input.failed = failed;
    input.unreachable = unreachable;
    input.fatal = fatal;
    input.finishedAtMs = NowUnixMilliseconds();
    const int64_t startedAtMs = state.scanStartedAtMs.load(std::memory_order_acquire);
    if (startedAtMs > 0) {
        input.durationMs = std::max<int64_t>(0, AppState::nowSteadyMs() - startedAtMs);
    }
    input.categoryCounts = categoryCounts;
    input.messages = messages;
    input.counts = messageCounts;
    std::string error;
    const auto stored = StoreScanFailureReport(
        input, DefaultScanFailureHistoryDirectory(Platform::GetAppDataDir()), input.finishedAtMs, &error);
    if (!stored.empty()) {
        DIAG_SYSTEM_FMT("Scan", "ScanFailureReportStored: id=%s failed=%d", stored.c_str(), failed);
    } else {
        DIAG_SYSTEM_FMT("Scan", "ScanFailureReportSkipped: %s", error.c_str());
    }
    return stored;
}

}  // namespace HarkenSearch
