#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>

#if __has_include("ScanDialogPresentation.h")
#include "ScanDialogPresentation.h"
#include "LibraryTaskProgress.h"
using namespace HarkenSearch;
static void Check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << "\n"; std::exit(1); }
}
int main(int argc, char** argv) {
    if (argc == 1 || std::string(argv[1]) == "--library-task-progress") {
        using Phase = LibraryTaskPhase;
        LibraryTaskNotice removal, scan, similarity;
        Check(!removal.Update(0, Phase::Idle, false, 0), "idle footer needs no space");
        Check(!scan.Update(1, Phase::Running, true, 1), "foreground progress suppresses fallback");
        const int fallbackRows = removal.Update(1, Phase::Running, false, 2) +
            scan.Update(1, Phase::Running, false, 2) +
            similarity.Update(1, Phase::Running, false, 2);
        Check(fallbackRows == 3, "all hidden progress owners get independent stacked rows");
        Check(!scan.Update(1, Phase::Running, true, 3), "returning to foreground removes its row");
        Check(scan.Update(1, Phase::Stopped, false, 4), "background stop is reported");
        Check(!scan.Update(1, Phase::Stopped, false, 8), "stop row expires");
        Check(removal.Update(1, Phase::Succeeded, false, 4), "hidden committed result is reported");
        Check(!removal.Update(1, Phase::Succeeded, false, 8), "success row expires");
        Check(removal.Update(2, Phase::NoMatch, false, 8), "no-match is a separate result");
        Check(similarity.Update(1, Phase::Failed, false, 4), "unread failure gets a row");
        Check(similarity.Update(1, Phase::Failed, false, 120), "unread failure does not expire");
        Check(!similarity.Update(1, Phase::Failed, true, 121), "opening details suppresses the fallback");
        Check(!similarity.Update(1, Phase::Failed, false, 122), "seen failure does not return");
        Check(similarity.Update(2, Phase::Failed, false, 123), "a new job failure is not suppressed");
        similarity.Dismiss();
        Check(!similarity.Update(2, Phase::Failed, false, 124), "explicit dismissal hides unread failure");

        FolderRemovalTask<int> task;
        std::promise<void> allowCommit;
        auto ready = allowCommit.get_future();
        Check(task.Start(7, "fixture", [&ready](const std::string&) { ready.wait(); return 0; }),
            "start returns without waiting for the transaction");
        Check(task.Active() && !task.Poll(7), "poll does not wait for unfinished work");
        Check(!task.Start(7, "second", [](const std::string&) { return 1; }), "duplicate task is not started");
        allowCommit.set_value();
        task.Wait();
        Check(!task.Poll(8) && !task.Active(), "stale library completion cannot be applied");
        Check(task.Start(8, "empty-root", [](const std::string&) { return 0; }), "new library starts safely");
        task.Wait();
        const auto result = task.Poll(8);
        Check(result && result->path == "empty-root" && result->result == 0 && !task.Active(),
            "same-library completion is delivered once even with zero audio rows");
        std::cout << "PASS: library task visibility, result lifetimes and bound completion\n";
        if (argc > 1) return 0;
    }
    if (argc == 1 || std::string(argv[1]) == "--sampling-gap") {
        ScanDialogMetrics metrics;
        ScanDialogView view; view.surface = ScanDialogSurface::Progress;
        view.phase = ScanDialogPhase::Ingesting;
        metrics.Update(1, 1000, 0, 1000, view);
        view.current = 10;
        metrics.Update(1, 1000, 0, 1250, view);
        view.current = 10000;
        auto rate = metrics.Update(1, 1000, 0, 101250, view);
        Check(!rate.speedKnown && rate.filesPerSecond == 0., "long observation gap must not present a whole-gap average as recent speed");
        Check(rate.elapsedMs == 100250, "window restoration retains the real total elapsed");
        view.current = 10010;
        rate = metrics.Update(1, 1000, 0, 101500, view);
        Check(rate.speedKnown && rate.filesPerSecond == 40., "recent sampling resumes from restoration");
        std::cout << "PASS: observation gap resets recent speed only\n";
        if (argc > 1) return 0;
    }
    if (argc == 1 || std::string(argv[1]) == "--streaming-total") {
        ScanDialogInput input;
        input.scanning = true;
        input.workflow.stage = ScanWorkflowStage::Ingesting;
        for (int discovered : {501, 1001, 19011, 38001}) {
            input.workflow.discovered = discovered;
            input.workflow.processed = discovered - 1;
            const auto view = BuildScanDialogView(input);
            Check(!view.progressKnown, "streaming discovered count must not masquerade as a final total at 99 percent");
            Check(view.current == discovered - 1, "unknown total still exposes the real processed count");
        }
        std::cout << "PASS: streaming total remains indeterminate\n";
        if (argc > 1) return 0;
    }
    if (argc == 1 || std::string(argv[1]) == "--batched-speed") {
        ScanDialogMetrics metrics;
        ScanDialogView view;
        view.surface = ScanDialogSurface::Progress;
        view.phase = ScanDialogPhase::Ingesting;
        metrics.Update(1, 1000, 0, 1000, view);
        view.current = 50;
        auto rate = metrics.Update(1, 1000, 0, 1500, view);
        Check(rate.speedKnown && rate.filesPerSecond > 0., "first completed batch produces a real measured rate");
        rate = metrics.Update(1, 1000, 0, 1750, view);
        Check(rate.speedKnown && rate.filesPerSecond > 0., "callback gap inside recent window must not flash zero");
        Check(std::abs(rate.filesPerSecond - 50. / .75) < .001, "recent rate includes the elapsed callback gap");
        for (int now = 2000; now <= 5000; now += 250)
            rate = metrics.Update(1, 1000, 0, now, view);
        Check(rate.filesPerSecond == 0., "real sustained inactivity expires the old rate");
        Check(rate.waitingForProgress && !rate.speedKnown, "sustained inactivity is explicit, not a repeated zero-rate claim");
        Check(rate.elapsedMs == 4000, "no-progress intervals still count toward total elapsed");
        view.current = 55;
        rate = metrics.Update(1, 1000, 0, 5250, view);
        Check(rate.speedKnown && rate.filesPerSecond > 0. && !rate.waitingForProgress, "new progress clears the waiting state");
        view.current = 1;
        rate = metrics.Update(1, 1000, 0, 5500, view);
        Check(!rate.speedKnown && !rate.waitingForProgress, "decreased counters reset rate history");
        view.current = 2;
        rate = metrics.Update(1, 1000, 0, 5400, view);
        Check(!rate.speedKnown && rate.filesPerSecond == 0., "backwards clock resets without negative rates");
        for (int now = 5650; now <= 100000; now += 250) {
            ++view.current;
            rate = metrics.Update(1, 1000, 0, now, view);
        }
        Check(rate.speedKnown && std::abs(rate.filesPerSecond - 4.) < .001, "long running rate remains a recent window not a task average");
        std::cout << "PASS: batched throughput and sustained inactivity\n";
        if (argc > 1) return 0;
    }
    ScanDialogMetrics metrics;
    ScanDialogView active;
    active.surface = ScanDialogSurface::Progress;
    active.phase = ScanDialogPhase::Ingesting;
    active.current = 10;
    auto timing = metrics.Update(1, 1000, 0, 1100, active);
    Check(timing.elapsedMs == 100 && !timing.speedKnown, "first frame starts elapsed time without invented speed");
    active.current = 30;
    timing = metrics.Update(1, 1000, 0, 1600, active);
    Check(timing.elapsedMs == 600 && timing.speedKnown && std::abs(timing.filesPerSecond - 40.) < .001, "speed follows actual processed delta");
    timing = metrics.Update(1, 1000, 0, 2100, active);
    Check(timing.speedKnown && timing.filesPerSecond == 20., "short batch gap uses the recent window");
    active.phase = ScanDialogPhase::Waveforms; active.current = 2;
    timing = metrics.Update(1, 1000, 0, 2200, active);
    Check(!timing.speedKnown && timing.elapsedMs == 1200, "stage change resets speed but not total elapsed");
    active.current = 12;
    timing = metrics.Update(1, 1000, 0, 2700, active);
    Check(timing.speedKnown && timing.filesPerSecond == 20., "waveform speed uses waveform counter");
    active.phase = ScanDialogPhase::Finalizing;
    timing = metrics.Update(1, 1000, 0, 2800, active);
    Check(!timing.speedKnown && timing.elapsedMs == 1800, "finalizing retains elapsed without stale speed");
    active.surface = ScanDialogSurface::Result; active.phase = ScanDialogPhase::Paused;
    timing = metrics.Update(1, 1000, -1, 3000, active);
    Check(timing.elapsedMs == 2000, "pause freezes total elapsed");
    timing = metrics.Update(1, 1000, -1, 8000, active);
    Check(timing.elapsedMs == 2000, "reading a paused result does not extend elapsed");
    active.surface = ScanDialogSurface::Progress; active.phase = ScanDialogPhase::Counting; active.current = 0;
    timing = metrics.Update(2, 10000, 0, 10000, active);
    Check(!timing.speedKnown && timing.elapsedMs == 0, "new task resets both metrics");
    active.surface = ScanDialogSurface::Result; active.phase = ScanDialogPhase::Completed;
    timing = metrics.Update(2, 10000, 1234, 13000, active);
    Check(timing.elapsedMs == 1234, "completed result uses actual recorded completion duration");
    timing = metrics.Update(3, 20000, 0, 25000, active);
    Check(timing.elapsedMs == 0, "zero-duration task does not count time until window restoration");
    Check(ScanProgressPercent(499, 500) == 99, "progress must not round unfinished work up to 100 percent");
    Check(ScanProgressPercent(500, 500) == 100 && ScanProgressPercent(0, 0) == 0, "complete and unknown progress");
    ScanDialogInput input;
    auto view = BuildScanDialogView(input);
    Check(view.surface == ScanDialogSurface::Setup && view.canClose, "idle is setup");
    input.scanning = true;
    input.workflow.stage = ScanWorkflowStage::Scanning;
    input.workflow.discovered = 3482;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Counting && !view.progressKnown, "enumerating has no false percentage");
    Check(view.canBackground && view.canStop && !view.canClose, "active scan actions");
    input.workflow.stage = ScanWorkflowStage::Ingesting;
    input.workflow.discovered = 7093; input.workflow.processed = 4823;
    view = BuildScanDialogView(input);
    Check(!view.progressKnown && view.current == 4823, "dynamic total is not advertised as a final denominator");
    input.ingestionTotalKnown = true;
    view = BuildScanDialogView(input);
    Check(view.current == 4823 && view.total == 7093 && view.progressKnown, "ingest uses file counters");
    Check(std::abs(view.fraction - 4823.f / 7093.f) < .0001f, "true ingest fraction");
    input.workflow.stage = ScanWorkflowStage::CachingMiniWaveforms;
    input.workflow.processed = 7093;
    input.workflow.miniWaveformsRequired = true;
    input.workflow.miniWaveformsTotal = 49; input.workflow.miniWaveformsCompleted = 31;
    view = BuildScanDialogView(input);
    Check(view.current == 31 && view.total == 49 && view.progressKnown, "waveform uses 31/49 not 7093/7093");
    Check(!view.canBackground && view.canStop, "foreground waveform completion gate remains");
    input.workflow.stage = ScanWorkflowStage::Finalizing;
    view = BuildScanDialogView(input);
    Check(!view.progressKnown && !view.canBackground, "finalizing has no false 100 percent");
    input.stopDisposition = ScanStopDisposition::PauseKeepCommitted;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Saving && !view.canStop && !view.canBackground, "saving is not already paused");
    input.stopDisposition = ScanStopDisposition::CancelRollback;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Revoking && !view.canClose, "revocation is not completion");
    input.stopDisposition = ScanStopDisposition::CancelKeepCommitted;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::CancellingKeepingCommitted && !view.canClose,
          "drive-root cancellation keeps committed items without entering pause or rollback");
    input.scanning = false; input.workflow.stage = ScanWorkflowStage::Paused;
    input.stopDisposition = ScanStopDisposition::PauseKeepCommitted;
    input.workflow.processed = 4823; input.workflow.succeeded = 4800;
    input.workflow.failed = 15; input.workflow.skipped = 8;
    view = BuildScanDialogView(input);
    Check(view.surface == ScanDialogSurface::Result && view.phase == ScanDialogPhase::Paused, "paused is only result not setup");
    Check(view.succeeded == 4800 && view.failed == 15 && view.skipped == 8 && view.unprocessed == 2270, "paused partition");
    input.workflow.stage = ScanWorkflowStage::Cancelled;
    input.stopDisposition = ScanStopDisposition::CancelRollback;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Cancelled, "rollback terminal");
    input.stopDisposition = ScanStopDisposition::CancelKeepCommitted;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Cancelled, "keep-committed cancellation remains a cancelled result");
    input.fatalFailure = true;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Failed, "rollback failure cannot say revoked");
    input = {}; input.workflow.stage = ScanWorkflowStage::Completed;
    input.workflow.foregroundTasksDrained = true;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Empty, "zero files is an empty result");
    input = {};
    input.reportedErrors = 1;
    view = BuildScanDialogView(input);
    Check(view.surface == ScanDialogSurface::Result && view.phase == ScanDialogPhase::Partial && view.failed == 1,
          "missing-root failure shows a result even with zero discovered audio");
    input = {};
    input.workflow.stage = ScanWorkflowStage::Completed;
    input.workflow.foregroundTasksDrained = true;
    input.workflow.discovered = input.workflow.processed = 7093;
    input.workflow.succeeded = 7022; input.workflow.failed = 42; input.workflow.skipped = 29;
    view = BuildScanDialogView(input);
    Check(view.phase == ScanDialogPhase::Partial && view.succeeded == 7022, "failed files are not successes");
    input.workflow.foregroundTasksDrained = false; input.completionPending = true;
    view = BuildScanDialogView(input);
    Check(view.surface == ScanDialogSurface::Progress && !view.progressKnown, "pending work cannot show result");
    Check(ClassifyScanFailure("Cannot read directory entry path under: X:/audio") == ScanFailureCategory::Path, "path reason");
    // One entry the scan could not read is recorded against that entry, so the row
    // names the file instead of falling back to "other" with its parent folder.
    const std::string entryReadFailure =
        "Cannot read file entry: X:/lib/BOM_\xF0\x9F\x92\xA5.wav "
        "(No mapping for the Unicode character exists in the target multi-byte code page.)";
    Check(ClassifyScanFailure(entryReadFailure) == ScanFailureCategory::Path, "unreadable entry is a path failure");
    Check(IsScanFailureEntryRead(entryReadFailure), "unreadable entry is distinguishable from a folder failure");
    Check(!IsScanFailureEntryRead("Cannot read directory: X:/lib"), "folder failures are not entry failures");
    // A disk that cannot deliver a file is told apart from a damaged file.
    const auto diskError = UnreadableAudioMessage("X:/lib/a (1).wav", false);
    const auto diskStall = UnreadableAudioMessage("/Volumes/D/b.wav", true);
    Check(ClassifyScanFailure(diskError) == ScanFailureCategory::Read &&
              ClassifyScanFailure(diskStall) == ScanFailureCategory::Read, "disk failures are read failures");
    Check(IsDiskFailure(diskError, kDiskReadErrorNote) && !IsDiskFailure(diskError, kDiskStalledNote) &&
              IsDiskFailure(diskStall, kDiskStalledNote), "read error and no response are told apart");
    Check(!IsDiskFailure("Failed to read audio info: X:/a.wav", kDiskReadErrorNote), "a damaged file is not a disk failure");
    Check(ScanFailurePathText(diskError) == "X:/lib/a (1).wav" && ScanFailurePathText(diskStall) == "/Volumes/D/b.wav",
          "disk failure rows keep the full path");
    Check(ScanFailureSubject(entryReadFailure) == "BOM_\xF0\x9F\x92\xA5.wav",
          "unreadable entry row names the file");
    Check(ScanFailurePathText(entryReadFailure) == "X:/lib/BOM_\xF0\x9F\x92\xA5.wav",
          "unreadable entry row exposes the full path");
    Check(ScanFailureDetailsOmitted({entryReadFailure}, 1, {1}) == 0, "one entry failure is fully listed");
    Check(ClassifyScanFailure("Scan folder is unavailable or is not a directory: X:/missing") == ScanFailureCategory::Path,
          "missing scan root is a path failure");
    Check(ClassifyScanFailure("Failed to decode audio: X:/a.wav") == ScanFailureCategory::Read, "decode reason");
    Check(ClassifyScanFailure("No audio samples: X:/a.wav") == ScanFailureCategory::Empty, "empty reason");
    Check(ClassifyScanFailure("Audio file too small to decode: X:/zero.wav") == ScanFailureCategory::Empty, "real scanner empty-file reason");
    Check(ClassifyScanFailure("Database write failed during scan") == ScanFailureCategory::Save, "save reason");
    const auto abortedWrite = BuildScanFailureSummary({"Scan aborted after database write failure; queued files were not imported."}, 1);
    Check(abortedWrite[static_cast<size_t>(ScanFailureCategory::Save)] == 1 &&
        abortedWrite[static_cast<size_t>(ScanFailureCategory::Other)] == 0,
        "queued files after database write failure count as save failures");
    const auto countedWrite = BuildScanFailureSummary({"Database write failed during scan: forced failure"}, 500, {500});
    Check(countedWrite[static_cast<size_t>(ScanFailureCategory::Save)] == 500 &&
        countedWrite[static_cast<size_t>(ScanFailureCategory::Other)] == 0,
        "one logged database write error retains its 500 failed-file count");
    const auto countedAbort = BuildScanFailureSummary({"Scan aborted after database write failure; queued files were not imported."}, 4, {4});
    Check(countedAbort[static_cast<size_t>(ScanFailureCategory::Save)] == 4 &&
        countedAbort[static_cast<size_t>(ScanFailureCategory::Other)] == 0,
        "queued write abort retains its represented-file count");
    const auto countedAndUnknown = BuildScanFailureSummary({"Database write failed during scan: forced failure"}, 5, {3});
    Check(countedAndUnknown[static_cast<size_t>(ScanFailureCategory::Save)] == 3 &&
        countedAndUnknown[static_cast<size_t>(ScanFailureCategory::Other)] == 2,
        "unrecorded failures remain unknown rather than inheriting a known reason");
    Check(ScanFailureDetailsOmitted({"Database write failed during scan: forced failure"}, 500, {500}) == 0,
        "one message representing 500 files is not reported as 499 omitted details");
    Check(ScanFailureDetailsOmitted({"Database write failed during scan: forced failure"}, 5, {3}) == 2,
        "unknown failures still appear as omitted details");
    ScanFailureCategoryCounts fullCounts{};
    fullCounts[static_cast<size_t>(ScanFailureCategory::Empty)] = 32;
    fullCounts[static_cast<size_t>(ScanFailureCategory::Save)] = 500;
    const auto cappedDetails = BuildScanFailureSummary(
        std::vector<std::string>(32, "No audio samples: X:/empty.wav"), 532,
        std::vector<int>(32, 1), &fullCounts);
    Check(cappedDetails[static_cast<size_t>(ScanFailureCategory::Empty)] == 32 &&
        cappedDetails[static_cast<size_t>(ScanFailureCategory::Save)] == 500 &&
        cappedDetails[static_cast<size_t>(ScanFailureCategory::Other)] == 0,
        "capped detail log does not lose later save-failure category totals");
    Check(ScanFailureDetailsOmitted(std::vector<std::string>(32, "No audio samples: X:/empty.wav"), 532,
        std::vector<int>(32, 1)) == 500, "capped log still reports missing file details");
    Check(ScanFailureRowLabel("Database write failed during scan: forced failure", "Save failed", 500) ==
        "Save failed (500)", "grouped row displays represented file count");
    Check(ScanFailureRowLabel("Database write failed during scan: forced failure", "Save failed", 0) ==
        "Save failed (0)", "diagnostic row shows that it represents zero failed files");
    Check(ClassifyScanFailure("Unexpected failure") == ScanFailureCategory::Other, "unclassified remains other");
    Check(ScanFailureSubject("Failed to read audio metadata: X:/音效/door.wav (bad tag)") == "door.wav", "failure row exposes filename");
    Check(ScanFailureSubject("Database write failed during scan").empty(), "no invented filename");
    Check(ScanFailureSubject("Failed to read audio metadata: X:/library (new)/door (1).wav (bad tag)") == "door (1).wav", "parentheses in names survive");
    Check(ScanFailureSubject("Failed to decode: X:/library (new)/door (1).wav") == "door (1).wav", "filename without diagnostic suffix survives");
    // The skip message carries the sizes the user sees in the detail; without
    // them the detail could only repeat "too small" with no threshold.
    Check(ClassifyScanFailure("Audio file too small to decode (56 bytes, minimum 128): X:/a/broken.wav") ==
        ScanFailureCategory::Empty, "recorded skip sizes keep the empty category");
    Check(ScanFailureSubject("Audio file too small to decode (56 bytes, minimum 128): X:/a/broken.wav") ==
        "broken.wav", "recorded skip sizes do not hide the filename");
    Check(ScanFailurePathText("Audio file too small to decode (56 bytes, minimum 128): X:/a/broken.wav") ==
        "X:/a/broken.wav", "recorded skip sizes still expose the full path");
    const std::string macEmptyPath = R"(/素材库/环境\风.wav)";
    const std::string macEmptyFailure = "Audio file too small to decode (0 bytes, minimum 128): " + macEmptyPath;
    Check(ScanFailureRowLabel(macEmptyFailure, "没有可播放的声音", 1) ==
        R"(环境\风.wav · 没有可播放的声音)", "POSIX failure row preserves a literal backslash in the file name");
    Check(ScanFailurePathText(macEmptyFailure) == macEmptyPath, "POSIX failure retains the full path");
    Check(ScanFailureSubject(R"(Audio file too small to decode (0 bytes, minimum 128): C:\素材库\风.wav)") ==
        "风.wav", "Windows failure treats backslashes as separators");
    Check(ScanFailurePathText(R"(Path not found: /素材库/目录\)") == R"(/素材库/目录\)",
        "POSIX path preserves a final literal backslash");
    std::uint64_t tooSmallBytes = 0, tooSmallMinimum = 0;
    Check(ParseScanFailureTooSmallSizes(macEmptyFailure, tooSmallBytes, tooSmallMinimum) &&
        tooSmallBytes == 0 && tooSmallMinimum == 128, "POSIX empty file records zero bytes and the actual minimum");
    Check(ScanFailureDetailsOmitted(std::vector<std::string>(32, macEmptyFailure), 221) == 189,
        "221 failures with 32 retained details report 189 omitted");
    Check(ParseScanFailureTooSmallSizes("Audio file too small to decode (56 bytes, minimum 128): X:/a/broken.wav",
        tooSmallBytes, tooSmallMinimum) && tooSmallBytes == 56 && tooSmallMinimum == 128,
        "skip sizes are read back verbatim");
    tooSmallBytes = tooSmallMinimum = 0;
    Check(!ParseScanFailureTooSmallSizes("Audio file too small to decode: X:/a/broken.wav",
        tooSmallBytes, tooSmallMinimum), "reports written before the sizes are not given numbers");
    Check(!ParseScanFailureTooSmallSizes("No audio samples: X:/a/empty.wav", tooSmallBytes, tooSmallMinimum),
        "only the size skip is parsed for sizes");
    auto cleanup = BuildCleanupScanSnapshot(true, false, false, 7, 20);
    Check(cleanup.stage == ScanWorkflowStage::Ingesting && cleanup.processed == 7 && cleanup.discovered == 20, "legacy cleanup retains real progress");
    ScanDialogInput cleanupInput;
    cleanupInput.workflow = cleanup; cleanupInput.scanning = true; cleanupInput.ingestionTotalKnown = true;
    Check(BuildScanDialogView(cleanupInput).progressKnown, "fixed cleanup retains its percentage");
    cleanup = BuildCleanupScanSnapshot(false, false, false, 20, 20);
    Check(CanEnterCompleted(cleanup), "legacy cleanup can show its terminal result");
    cleanup = BuildCleanupScanSnapshot(false, false, false, 0, 4);
    Check(CanEnterCompleted(cleanup), "small cleanup completes even when its throttled callback omitted final progress");
    cleanup = BuildCleanupScanSnapshot(false, true, false, 7, 20);
    Check(cleanup.stage == ScanWorkflowStage::Cancelled, "cleanup stop is distinct from completion");
    Check(ScanDiagnosticTailUtf8(std::string(20, 'a') + "中文日志", 10) == "文日志", "diagnostic clipping starts on a UTF-8 boundary");
    auto failures = BuildScanFailureSummary({"Failed to decode audio: X:/a.wav", "Database write failed during scan"}, 5);
    Check(failures[1] == 1 && failures[3] == 1 && failures[4] == 3, "unrecorded reasons remain unknown not invented");
    std::cout << "PASS: scan presentation states, truthful counts and failure categories\n";
}
#else
int main() { std::cerr << "FAIL: scan dialog presentation is not implemented\n"; return 1; }
#endif
