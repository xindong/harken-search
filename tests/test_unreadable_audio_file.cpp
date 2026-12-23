// One audio file the disk cannot deliver must not hold up the rest of a scan.
// The read hook stands in for a bad sector: it fails a read, or never returns.
#include "BackfillQueue.h"
#include "BackfillWorkerPool.h"
#include "Database.h"
#include "FileReadGuard.h"
#include "ScanFailureHistoryCapture.h"
#include "WaveformExtractor.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace Guard = HarkenSearch::FileReadGuard;
using Clock = std::chrono::steady_clock;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    (condition ? std::cout : std::cerr) << (condition ? "PASS: " : "FAIL: ") << message << std::endl;
    if (!condition) ++g_failures;
}

double secondsSince(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// declaredFrames > frames makes a file that is cut short but readable.
void writeToneWav(const fs::path& path, uint32_t frames, uint32_t declaredFrames = 0) {
    if (declaredFrames == 0) declaredFrames = frames;
    std::ofstream out(path, std::ios::binary);
    const auto put32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    const auto put16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("RIFF", 4); put32(36 + declaredFrames * 2);
    out.write("WAVEfmt ", 8); put32(16); put16(1); put16(1);
    put32(48000); put32(96000); put16(2); put16(16);
    out.write("data", 4); put32(declaredFrames * 2);
    std::vector<int16_t> samples(frames);
    for (uint32_t i = 0; i < frames; ++i)
        samples[i] = static_cast<int16_t>(12000.0 * std::sin(i * 0.05));
    out.write(reinterpret_cast<const char*>(samples.data()), frames * 2);
}

// Scripted disk. A path can fail from its Nth read on, hang from its Nth read
// on, or answer slowly.
struct FakeDisk {
    std::mutex mutex;
    std::condition_variable released;
    std::set<std::string> failing, hanging, slow;
    int healthyReads = 3;
    std::map<std::string, int> reads;
    std::map<std::string, int> badReads;
    bool release = false;
    std::atomic<int> stuckNow{0};

    bool onRead(const std::string& path) {
        const std::string name = fs::u8path(path).filename().u8string();
        std::unique_lock<std::mutex> lock(mutex);
        const int index = reads[name]++;
        if (slow.count(name)) {
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return false;
        }
        if (index < healthyReads) return false;
        if (failing.count(name)) {
            ++badReads[name];
            return true;
        }
        if (hanging.count(name) && !release) {
            ++stuckNow;
            released.wait(lock, [&] { return release; });
            --stuckNow;
        }
        return false;
    }
    void releaseAll() {
        { std::lock_guard<std::mutex> lock(mutex); release = true; }
        released.notify_all();
    }
};

FakeDisk* installDisk(int64_t stallLimitMs) {
    auto* disk = new FakeDisk;  // left-behind reads may outlive the test case
    Guard::g_testStallLimitMs = stallLimitMs;
    Guard::g_testReadHook = [disk](const std::string& path) { return disk->onRead(path); };
    return disk;
}

void retireDisk(FakeDisk* disk) {
    disk->releaseAll();
    Guard::g_testStallLimitMs = 0;
    for (int i = 0; i < 400 && Guard::Detail::g_testAbandonedReads.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(Guard::Detail::g_testAbandonedReads.load() == 0, "left-behind reads end once the disk answers");
}

fs::path makeRoot(const char* name) {
    const fs::path root = fs::temp_directory_path() /
        (std::string("harken_unreadable_") + name + "_" +
         std::to_string(Clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    return root;
}

void testReadErrorEndsTheFile(const fs::path& root) {
    const fs::path bad = root / "bad.wav";
    const fs::path cut = root / "cut.wav";
    writeToneWav(bad, 480000);
    writeToneWav(cut, 240000, 480000);
    auto* disk = installDisk(5000);
    disk->failing = {"bad.wav"};

    WaveformExtractResult mini;
    check(!WaveformExtractor::ExtractMini(bad.u8string(), 0, mini) &&
              mini.errorCode == Guard::kReadFailedCode && mini.peaks.empty(),
          "overview waveform reports the read error, got '" + mini.errorCode + "'");
    check(disk->badReads["bad.wav"] == 1,
          "the bad file is not asked again after its first read error, asked " +
              std::to_string(disk->badReads["bad.wav"]) + " time(s)");

    disk->reads.clear();
    disk->badReads.clear();
    WaveformExtractResult detail;
    check(!WaveformExtractor::ExtractDetail(bad.u8string(), 1000, true, detail) &&
              detail.errorCode == Guard::kReadFailedCode,
          "detail waveform reports the read error, got '" + detail.errorCode + "'");
    check(disk->badReads["bad.wav"] == 1, "the decoder stops at its first read error");

    // Bad from the very first byte: the decoder then probes every format it knows.
    disk->healthyReads = 0;
    const auto probeStart = Clock::now();
    WaveformExtractResult unopened;
    check(!WaveformExtractor::ExtractDetail(bad.u8string(), 1000, true, unopened) &&
              unopened.errorCode == Guard::kReadFailedCode,
          "a file that cannot even be opened reports the read error, got '" + unopened.errorCode + "'");
    check(secondsSince(probeStart) < 1.0, "probing the formats ends at once");
    disk->healthyReads = 3;

    WaveformExtractResult partial;
    check(WaveformExtractor::ExtractMini(cut.u8string(), 0, partial) && !partial.peaks.empty(),
          "a readable file that is merely cut short keeps its waveform");
    retireDisk(disk);
}

void testSlowIsNotBroken(const fs::path& root) {
    const fs::path slow = root / "slow.wav";
    writeToneWav(slow, 480000);
    auto* disk = installDisk(400);
    disk->slow = {"slow.wav"};
    const auto start = Clock::now();
    WaveformExtractResult mini;
    const bool ok = WaveformExtractor::ExtractMini(slow.u8string(), 128, mini);
    const double elapsed = secondsSince(start);
    check(ok && mini.errorCode.empty(), "a slow file that keeps delivering succeeds");
    check(elapsed > 0.8, "the slow read really took longer than the stall limit: " +
                             std::to_string(elapsed) + " s");
    retireDisk(disk);
}

void testStalledFileIsGivenUp(const fs::path& root) {
    const fs::path stuck = root / "stuck.wav";
    const fs::path other = root / "stuck2.wav";
    writeToneWav(stuck, 480000);
    writeToneWav(other, 480000);
    auto* disk = installDisk(400);
    disk->hanging = {"stuck.wav", "stuck2.wav"};
    auto start = Clock::now();
    WaveformExtractResult mini;
    check(!WaveformExtractor::ExtractMini(stuck.u8string(), 0, mini) &&
              mini.errorCode == Guard::kReadStalledCode,
          "a file that never answers is given up, got '" + mini.errorCode + "'");
    check(secondsSince(start) < 3.0, "giving up takes about the stall limit");

    Guard::g_testStallLimitMs = 60000;
    std::atomic<bool> cancel{false};
    std::thread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        cancel = true;
    });
    start = Clock::now();
    WaveformExtractResult cancelled;
    check(!WaveformExtractor::ExtractMini(other.u8string(), 0, cancelled, false, &cancel) &&
              cancelled.errorCode == "cancelled",
          "cancelling leaves a stuck read, got '" + cancelled.errorCode + "'");
    check(secondsSince(start) < 1.5, "cancelling does not wait for the disk: " +
                                         std::to_string(secondsSince(start)) + " s");
    stopper.join();
    retireDisk(disk);
}

// A disk retrying one bad sector makes every other read on it wait as well.
void testNeighbourOfStuckFileIsNotBlamed(const fs::path& root) {
    const fs::path stuck = root / "first.wav";
    const fs::path healthy = root / "second.wav";
    writeToneWav(stuck, 480000);
    writeToneWav(healthy, 480000);
    auto* disk = installDisk(600);
    disk->hanging = {"first.wav", "second.wav"};
    WaveformExtractResult first, second;
    bool firstOk = true, secondOk = false;
    std::thread a([&] { firstOk = WaveformExtractor::ExtractMini(stuck.u8string(), 0, first); });
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    std::thread b([&] { secondOk = WaveformExtractor::ExtractMini(healthy.u8string(), 0, second); });
    a.join();
    // Past the healthy file's own 600 ms as well, but it was only waiting its turn.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    disk->releaseAll();
    b.join();
    check(!firstOk && first.errorCode == Guard::kReadStalledCode, "the stuck file is given up");
    check(secondOk, "a healthy file waiting behind it still succeeds, got '" + second.errorCode + "'");
    retireDisk(disk);
}

// The cover step and the waveform step can be inside the same stuck file at once.
void testStuckFileIsGivenUpOnceForEveryStep(const fs::path& root) {
    const fs::path stuck = root / "shared.wav";
    writeToneWav(stuck, 480000);
    auto* disk = installDisk(600);
    disk->hanging = {"shared.wav"};
    const auto start = Clock::now();
    WaveformExtractResult first, second, later;
    std::thread a([&] { WaveformExtractor::ExtractMini(stuck.u8string(), 0, first); });
    std::thread b([&] { WaveformExtractor::ExtractDetail(stuck.u8string(), 1000, true, second); });
    a.join();
    b.join();
    check(first.errorCode == Guard::kReadStalledCode && second.errorCode == Guard::kReadStalledCode,
          "both steps give the file up");
    check(secondsSince(start) < 1.1, "they wait one limit together, not one each: " +
                                         std::to_string(secondsSince(start)) + " s");
    const int stuckReads = disk->stuckNow;
    WaveformExtractor::ExtractMini(stuck.u8string(), 0, later);
    check(later.errorCode == Guard::kReadStalledCode && disk->stuckNow == stuckReads,
          "a file whose read is still hanging is not asked again");
    retireDisk(disk);
    WaveformExtractResult recovered;
    Guard::g_testReadHook = nullptr;
    check(WaveformExtractor::ExtractMini(stuck.u8string(), 0, recovered),
          "it is read normally once the disk answers");
}

void testDisksAreJudgedSeparately() {
    using Guard::Detail::VolumeOf;
    using Guard::Detail::Waiting;
    check(VolumeOf("/Volumes/Bad Disk/a/b.wav") == "/Volumes/Bad Disk" &&
              VolumeOf("/Users/me/a.wav") == "/" && VolumeOf("D:\\sfx\\a.wav") == "D:" &&
              VolumeOf("\\\\nas\\sfx\\a.wav") == "\\\\nas\\sfx",
          "paths are sorted by disk");
    Guard::g_testStallLimitMs = 0;
    Waiting onBadDisk("/Volumes/Bad Disk/next.wav");
    Waiting onGoodDisk("/Volumes/Good Disk/next.wav");
    check(onBadDisk.WaitedLongest() && onGoodDisk.WaitedLongest(), "disks do not queue behind each other");
    for (int i = 0; i < 8; ++i) Waiting::MarkHanging("/Volumes/Bad Disk/" + std::to_string(i) + ".wav");
    check(onBadDisk.Limit() < Guard::kStallLimit, "a disk with many hanging files is given up faster");
    check(onGoodDisk.Limit() == Guard::kStallLimit, "another disk keeps its full time to spin up");
    for (int i = 0; i < 8; ++i) Waiting::ReadReturned("/Volumes/Bad Disk/" + std::to_string(i) + ".wav");
    check(onBadDisk.Limit() == Guard::kStallLimit, "the disk is trusted again once it answers");
}

void testScanFinishesAndNamesTheFiles(const fs::path& root) {
    const fs::path media = root / "media";
    fs::create_directories(media);
    constexpr int kFiles = 10;
    for (int i = 0; i < kFiles; ++i)
        writeToneWav(media / ("file" + std::to_string(i) + ".wav"), 480000);
    const fs::path dbPath = root / "scan.db";
    constexpr int64_t kSession = 7001;
    constexpr int64_t kGeneration = 71;
    const int waveform = static_cast<int>(aura::BackfillJobKind::WaveformL1Overview);

    Database db;
    if (!db.open(dbPath.u8string())) {
        check(false, "open database: " + db.getLastError());
        return;
    }
    ScanStats stats = db.scanDirectoryEx(media.u8string(), false, false, false, nullptr, nullptr, 2,
                                         /*completeImport=*/false, /*enqueueExtraction=*/false);
    check(stats.added == kFiles && stats.failedFiles == 0, "all files are indexed");

    std::vector<int64_t> ids;
    for (int i = 0; i < kFiles; ++i) {
        const auto rec = db.getFileByPath((media / ("file" + std::to_string(i) + ".wav")).u8string());
        ids.push_back(rec.id);
        db.markBackfillPending(rec.id, waveform);
    }
    check(db.resetScanForegroundCompletionSession(kSession) &&
              db.seedScanForegroundCompletionRows(kSession, ids, true, false),
          "seed the scan's waveform step");

    auto* disk = installDisk(500);
    disk->failing = {"file3.wav"};
    disk->hanging = {"file7.wav"};
    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), kGeneration);
    queue.rebuildFromDatabase(&db, 64);
    aura::BackfillWorkerPool workers;
    workers.start(dbPath.u8string(), kGeneration, &queue, 3);
    const auto start = Clock::now();
    while (secondsSince(start) < 20.0 && !db.getScanForegroundCompletionCounts(kSession).complete())
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    const auto counts = db.getScanForegroundCompletionCounts(kSession);
    check(counts.complete() && counts.miniTerminal == kFiles,
          "the waveform step finishes: " + std::to_string(counts.miniTerminal) + "/" +
              std::to_string(counts.total));
    for (int i = 0; i < 200 && db.countBackfillPendingKind(waveform) > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    check(db.countBackfillPendingKind(waveform) == 0, "unreadable files are not queued again");
    workers.stop();

    const auto unreadable = db.getScanForegroundUnreadableFiles(kSession);
    check(unreadable.size() == 2 &&
              unreadable[0].filePath == (media / "file3.wav").u8string() &&
              unreadable[0].reason == Guard::kReadFailedCode &&
              unreadable[1].filePath == (media / "file7.wav").u8string() &&
              unreadable[1].reason == Guard::kReadStalledCode,
          "exactly the two bad files are listed with their reasons");

    AppState state;
    check(HarkenSearch::AddUnreadableScanFiles(state, db, kSession, stats) == 2, "two failures reported");
    const auto outcome = state.getScanWorkflowSnapshot();
    check(outcome.succeeded == 8 && outcome.failed == 2 && outcome.skipped == 0 &&
              outcome.succeeded + outcome.failed == outcome.discovered,
          "finished plus failed equals the total");
    const auto errors = state.getScanErrors();
    check(errors.size() == 2 && HarkenSearch::ScanFailureSubject(errors[0]) == "file3.wav" &&
              HarkenSearch::ScanFailureSubject(errors[1]) == "file7.wav" &&
              HarkenSearch::ClassifyScanFailure(errors[0]) == HarkenSearch::ScanFailureCategory::Read &&
              HarkenSearch::ClassifyScanFailure(errors[1]) == HarkenSearch::ScanFailureCategory::Read,
          "the result window names both files as unreadable");

    // A rescan that only had to fill in missing waveforms counted these files as
    // skipped, so that is where an unreadable one has to come from.
    constexpr int64_t kRescan = 7002;
    aura::BackfillQueue rescanQueue;
    rescanQueue.onDbOpened(dbPath.u8string(), kGeneration);
    ScanStats rescan = db.scanDirectoryEx(media.u8string(), false, true, false, nullptr, nullptr, 2,
                                          /*completeImport=*/false, /*enqueueExtraction=*/true,
                                          &rescanQueue, dbPath.u8string(), kGeneration, kRescan);
    check(rescan.skipped == kFiles && rescan.skippedWaveformFileIds.count(ids[3]) == 1,
          "the rescan skips every file but still asks for the missing waveform");
    db.markScanForegroundMiniTerminal(kRescan, ids[3], ScanForegroundTerminalState::Failed, Guard::kReadFailedCode);
    AppState rescanState;
    HarkenSearch::AddUnreadableScanFiles(rescanState, db, kRescan, rescan);
    const auto again = rescanState.getScanWorkflowSnapshot();
    check(again.succeeded == 0 && again.skipped == kFiles - 1 && again.failed == 1,
          "an unreadable file found by a rescan moves from skipped to failed");
    rescanQueue.shutdown();
    for (const int64_t id : ids) db.clearBackfillPending(id, waveform);

    // Stopping while a worker is inside a stuck read.
    disk->releaseAll();
    for (int i = 0; i < 400 && Guard::Detail::g_testAbandonedReads.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    { std::lock_guard<std::mutex> lock(disk->mutex); disk->release = false; }
    { std::lock_guard<std::mutex> lock(disk->mutex); disk->reads.clear(); }
    Guard::g_testStallLimitMs = 60000;
    db.markBackfillPending(ids[7], waveform);
    queue.onDbOpened(dbPath.u8string(), kGeneration + 1);
    queue.rebuildFromDatabase(&db, 64);
    const int stuckBefore = disk->stuckNow;
    workers.start(dbPath.u8string(), kGeneration + 1, &queue, 1);
    for (int i = 0; i < 400 && disk->stuckNow == stuckBefore; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(disk->stuckNow > stuckBefore, "a worker is inside the stuck read");
    const auto stopStart = Clock::now();
    workers.stop();
    check(secondsSince(stopStart) < 1.5, "stopping does not wait for the disk: " +
                                             std::to_string(secondsSince(stopStart)) + " s");
    check(db.countBackfillPendingKind(waveform) == 1, "a stopped file stays queued and is not marked failed");
    retireDisk(disk);
    queue.shutdown();
    db.close();
}

void testScanStopLeavesStuckFile(const fs::path& root) {
    const fs::path media = root / "stuck_scan";
    fs::create_directories(media);
    writeToneWav(media / "good.wav", 48000);
    writeToneWav(media / "stuck.wav", 48000);
    auto* disk = installDisk(60000);
    disk->healthyReads = 0;
    disk->hanging = {"stuck.wav"};
    Database db;
    if (!db.open((root / "stuck.db").u8string())) {
        check(false, "open database: " + db.getLastError());
        return;
    }
    std::atomic<bool> cancel{false};
    std::thread stopper([&] {
        for (int i = 0; i < 500 && disk->stuckNow == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        cancel = true;
    });
    const auto start = Clock::now();
    const auto stats = db.scanDirectoryEx(media.u8string(), false, false, false, nullptr, &cancel, 2,
                                          /*completeImport=*/false, /*enqueueExtraction=*/false);
    stopper.join();
    check(disk->stuckNow > 0, "the scan really was inside a stuck read");
    check(secondsSince(start) < 5.0, "stopping the scan does not wait for the disk: " +
                                         std::to_string(secondsSince(start)) + " s");
    check(stats.failedFiles == 0, "the file being read when the scan stopped is not called failed");
    retireDisk(disk);
    db.close();
}

} // namespace

int main() {
    const fs::path root = makeRoot("audio");
    testReadErrorEndsTheFile(root);
    testSlowIsNotBroken(root);
    testStalledFileIsGivenUp(root);
    testNeighbourOfStuckFileIsNotBlamed(root);
    testStuckFileIsGivenUpOnceForEveryStep(root);
    testDisksAreJudgedSeparately();
    testScanFinishesAndNamesTheFiles(root);
    testScanStopLeavesStuckFile(root);
    Guard::g_testReadHook = nullptr;
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cout << (g_failures ? "FAILED " : "ALL PASSED ") << g_failures << std::endl;
    return g_failures ? 1 : 0;
}
