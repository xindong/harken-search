#pragma once

// App-layer half of the local scan failure reports.
//
// Two scan owners commit a finished scan: the UI thread in main.cpp and the
// Windows isolation test path in WindowsMain.cpp. They already share the same
// aggregation, so the report is built and stored in one place here instead of
// being written twice with drifting rules.

#include "AppState.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "FileReadGuard.h"
#include "ScanFailureHistory.h"
#include "platform/system.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

namespace HarkenSearch {

// Stores the failures of the scan that just finished and reports the outcome to
// diagnostics. A scan without failures writes nothing. Returns the stored
// report identity, or an empty string when nothing was written.
//
// One task never writes two reports: whichever owner commits first records it,
// a second commit of the same generation is ignored. moreFailuresFound rewrites
// that report instead, for failures found after the files were indexed.
inline std::string RecordScanFailureHistory(
    AppState& state,
    int discovered, int succeeded, int skipped, int failed, int unreachable, bool fatal,
    const std::vector<std::string>& messages, const std::vector<int>& messageCounts,
    const ScanFailureCategoryCounts& categoryCounts,
    bool moreFailuresFound = false) {
    if (failed <= 0 && !fatal) return {};
    static std::mutex recordedMutex;
    static uint64_t recordedGeneration = 0;
    static std::string recordedId;
    std::lock_guard<std::mutex> lock(recordedMutex);
    const uint64_t generation = state.scanTaskGeneration.load(std::memory_order_acquire);
    const bool recorded = generation != 0 && recordedGeneration == generation;
    if (recorded && !moreFailuresFound) return {};
    ScanFailureReportInput input;
    if (recorded) input.id = recordedId;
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
    recordedGeneration = generation;
    recordedId = stored;
    if (!stored.empty()) {
        DIAG_SYSTEM_FMT("Scan", "ScanFailureReportStored: id=%s failed=%d", stored.c_str(), failed);
    } else {
        DIAG_SYSTEM_FMT("Scan", "ScanFailureReportSkipped: %s", error.c_str());
    }
    return stored;
}

// Moves the files whose waveform step hit a dead spot on the disk from
// "imported" (or "skipped", when only the waveform was missing) to "failed", so
// the result window counts and names them. Returns how many there were.
inline int AddUnreadableScanFiles(AppState& state, Database& database,
                                  int64_t scanSessionId, ScanStats& combined) {
    const auto files = database.getScanForegroundUnreadableFiles(scanSessionId);
    if (files.empty()) return 0;
    ScanStats found;
    for (const auto& file : files) {
        int& countedAs = combined.skippedWaveformFileIds.count(file.fileId)
            ? combined.skipped : combined.ingested;
        countedAs = std::max(0, countedAs - 1);
        found.addError(UnreadableAudioMessage(file.filePath, file.reason == FileReadGuard::kReadStalledCode));
    }
    found.failedFiles = static_cast<int>(files.size());
    combined.mergeFrom(found);
    state.setScanOutcome(combined.total, combined.total, combined.ingested,
                         combined.skipped, combined.failedFiles);
    state.scanErrorCount = combined.errors;
    state.addScanErrors(found.errorMessages, found.errorMessageCounts, found.errorCategoryCounts, 0);
    DIAG_SYSTEM_FMT("Scan", "ScanUnreadableFiles: session=%lld count=%d",
                    (long long)scanSessionId, found.failedFiles);
    return found.failedFiles;
}

// Call once the waveform step has drained and before the scan is declared over.
inline void ReportUnreadableScanFiles(AppState& state, Database& database,
                                      int64_t scanSessionId, ScanStats& combined) {
    if (AddUnreadableScanFiles(state, database, scanSessionId, combined) == 0) return;
    RecordScanFailureHistory(state, combined.total, combined.ingested, combined.skipped,
        combined.failedFiles, combined.unreachable, combined.fatalFailure,
        combined.errorMessages, combined.errorMessageCounts, combined.errorCategoryCounts,
        /*moreFailuresFound=*/true);
}

}  // namespace HarkenSearch
