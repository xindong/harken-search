// BUG-20261221-MINI-HIDDEN-WHILE-BUSY: mini waveforms already stored in the
// library must reach the list while a waveform rebuild runs, while one file's
// read never comes back, and again after the user pauses a scan and keeps it.
//
// Real WaveformWorker, real Database, real WAV files. The read hook stands in
// for a bad sector that never answers.
#include "AppState.h"
#include "AsyncWorker.h"
#include "AudioEngine.h"
#include "BackgroundIoPolicy.h"
#include "Database.h"
#include "FileReadGuard.h"
#include "WaveformCacheRemoval.h"
#include "WaveformRebuildRuntimeState.h"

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

extern AppState* g_appState;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    (condition ? std::cout : std::cerr) << (condition ? "PASS: " : "FAIL: ") << message << std::endl;
    if (!condition) ++g_failures;
}

void writeToneWav(const fs::path& path, uint32_t frames) {
    std::ofstream out(path, std::ios::binary);
    const auto put32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    const auto put16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("RIFF", 4); put32(36 + frames * 2);
    out.write("WAVEfmt ", 8); put32(16); put16(1); put16(1);
    put32(48000); put32(96000); put16(2); put16(16);
    out.write("data", 4); put32(frames * 2);
    std::vector<int16_t> samples(frames);
    for (uint32_t i = 0; i < frames; ++i)
        samples[i] = static_cast<int16_t>(12000.0 * std::sin(i * 0.05));
    out.write(reinterpret_cast<const char*>(samples.data()), frames * 2);
}

// A disk on which the named files stop answering after their first reads.
struct HangingDisk {
    std::mutex mutex;
    std::condition_variable released;
    std::set<std::string> hanging;
    std::map<std::string, int> reads;
    bool release = false;
    std::atomic<int> stuckNow{0};

    bool onRead(const std::string& path) {
        const std::string name = fs::u8path(path).filename().u8string();
        std::unique_lock<std::mutex> lock(mutex);
        const int index = reads[name]++;
        if (index >= 2 && hanging.count(name) && !release) {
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

HangingDisk* installDisk(const std::set<std::string>& hanging) {
    auto* disk = new HangingDisk;  // left-behind reads may outlive the case
    disk->hanging = hanging;
    Guard::g_testStallLimitMs = 60000;  // longer than any wait below
    Guard::g_testReadHook = [disk](const std::string& path) { return disk->onRead(path); };
    return disk;
}

// Release the disk, stop the worker, and wait for any read left behind
// before the hook goes: a released decoder may still be reading through it.
void retireDisk(HangingDisk* disk, WaveformWorker& worker) {
    disk->releaseAll();
    worker.stop();
    for (int i = 0; i < 500 && (disk->stuckNow.load() > 0 ||
                                Guard::Detail::g_testAbandonedReads.load() > 0); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Guard::g_testReadHook = nullptr;
    Guard::g_testStallLimitMs = 0;
}

bool waitUntilStuck(HangingDisk& disk) {
    for (int i = 0; i < 500 && disk.stuckNow.load() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return disk.stuckNow.load() > 0;
}

// Collects results until every wanted path has one or the time is up.
std::map<std::string, WaveformResult> collect(WaveformWorker& worker,
                                              const std::set<std::string>& wanted,
                                              std::chrono::milliseconds timeout) {
    std::map<std::string, WaveformResult> got;
    const auto deadline = Clock::now() + timeout;
    std::vector<WaveformResult> batch;
    while (Clock::now() < deadline) {
        batch.clear();
        worker.pollResults(batch, 16);
        for (auto& result : batch) {
            if (wanted.count(result.filePath)) got[result.filePath] = result;
        }
        bool all = true;
        for (const auto& path : wanted) all = all && got.count(path) > 0;
        if (all) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return got;
}

bool shows(const std::map<std::string, WaveformResult>& got, const std::string& path) {
    const auto it = got.find(path);
    return it != got.end() && it->second.success && it->second.waveform.isReady &&
           !it->second.waveform.peaks.empty();
}

bool popsAll(AppState& state, std::set<std::string> expected) {
    std::string path;
    while (state.popNextPendingWaveform(path)) expected.erase(path);
    return expected.empty();
}

struct Library {
    fs::path root;
    Database db;
    std::map<std::string, std::string> paths;   // name -> full path
    std::map<std::string, int64_t> ids;

    explicit Library(const char* name) {
        root = fs::temp_directory_path() /
            (std::string("harken_mini_busy_") + name + "_" +
             std::to_string(Clock::now().time_since_epoch().count()));
        fs::create_directories(root);
    }
    bool open() { return db.open((root / "library.db").u8string()); }
    // stored=true writes a mini waveform the way a finished scan leaves it.
    bool add(const std::string& name, bool stored) {
        const fs::path path = root / name;
        writeToneWav(path, 96000);
        AudioRecord record;
        record.filePath = path.u8string();
        record.fileName = name;
        record.extension = ".wav";
        record.fileSize = static_cast<uint64_t>(fs::file_size(path));
        record.totalFrames = 96000;
        record.sampleRate = 48000;
        record.channels = 1;
        if (!db.addFile(record)) return false;
        paths[name] = record.filePath;
        ids[name] = db.getFileByPath(record.filePath).id;
        if (!stored) return true;
        std::vector<float> peaks(64);
        for (size_t i = 0; i < peaks.size(); ++i) peaks[i] = 0.2f + 0.01f * static_cast<float>(i % 40);
        return db.saveWaveformByPath(record.filePath, peaks, -18.0f, 1);
    }
};

// a) While a waveform rebuild is busy with a file, the visible rows whose
//    minis are already stored are still queued, read and shown; a row with
//    nothing stored waits for the rebuild instead of being decoded or asked
//    for again, and asks again once the rebuild ends.
void testRebuildKeepsStoredMinisVisible() {
    Library lib("rebuild");
    check(lib.open() && lib.add("rebuilding.wav", true) && lib.add("stored_a.wav", true) &&
              lib.add("stored_b.wav", true) && lib.add("empty.wav", false),
          "a) fixture library opens with stored and missing minis");
    HangingDisk* disk = installDisk({"rebuilding.wav"});

    AppState state;
    g_appState = &state;
    WaveformWorker worker;
    worker.start(&lib.db, 1);          // the rebuild runs on one worker thread
    state.waveformRebuildActive = true;
    BackgroundIoContext io;
    io.waveformRebuildActive = state.waveformRebuildActive;
    const auto decision = ResolveMiniWaveformWorkerDecision(io);
    worker.setThrottleMode(ShouldThrottleWaveformWorker(
        io.waveformRebuildActive, io.detailPending, decision.throttleWorker));
    check(worker.submitFullRebuildRequest(lib.paths["rebuilding.wav"], lib.ids["rebuilding.wav"], true),
          "a) the rebuild takes its file");
    check(waitUntilStuck(*disk), "a) the rebuild is busy reading its file");

#ifndef HARKEN_MINI_BUSY_BASELINE
    const auto& rebuilding = lib.paths.at("rebuilding.wav");
    check(worker.submitVisibleCacheRequest(rebuilding),
          "a) an active decode cannot reject a stored mini lookup for the same file");
    const auto samePath = collect(worker, {rebuilding}, std::chrono::milliseconds(1500));
    check(shows(samePath, rebuilding) && samePath.at(rebuilding).fromCache,
          "a) the cached mini for the file being rebuilt arrives without waiting for its decode");
#endif

    // The list asks for the visible rows the way ScheduleMiniWaveformRequestsForRange does.
    for (const char* name : {"stored_a.wav", "stored_b.wav", "empty.wav"})
        state.addPendingWaveform(lib.paths[name], true);
    check(popsAll(state, {lib.paths["stored_a.wav"], lib.paths["stored_b.wav"], lib.paths["empty.wav"]}),
          "a) visible rows are queued while the rebuild runs");

    for (const char* name : {"stored_a.wav", "stored_b.wav", "empty.wav"})
        worker.submitVisibleCacheRequest(lib.paths[name]);
    const auto got = collect(worker,
        {lib.paths["stored_a.wav"], lib.paths["stored_b.wav"], lib.paths["empty.wav"]},
        std::chrono::milliseconds(3000));
    check(shows(got, lib.paths["stored_a.wav"]) && shows(got, lib.paths["stored_b.wav"]),
          "a) stored minis come back while the rebuild is still busy");
    const auto empty = got.find(lib.paths["empty.wav"]);
    check(empty != got.end() && !empty->second.success &&
              empty->second.errorCode == "mini_cache_miss_no_decode",
          "a) a row with nothing stored is only looked up, not decoded");

#ifndef HARKEN_MINI_BUSY_BASELINE
    const auto lookup = ResolveMiniWaveformWorkerDecision([] {
        BackgroundIoContext ctx;
        ctx.waveformRebuildActive = true;
        return ctx;
    }());
    check(lookup.submitListBudget == 0 && lookup.rebuildStoredLookupBudget > 0,
          "a) Windows list keeps reading stored minis during a rebuild, and decodes none");

    check(state.holdVisibleMiniMissForRebuild(lib.paths["empty.wav"]),
          "a) the miss is held for the rebuild instead of being decoded");
    state.addPendingWaveform(lib.paths["empty.wav"], true);
    std::string next;
    check(!state.popNextPendingWaveform(next),
          "a) the held row is not looked up again every frame");
    aura::waveform_rebuild::WaveformRebuildRuntimeState runtime;
    runtime.Reset(state, false);
    state.addPendingWaveform(lib.paths["empty.wav"], true);
    check(popsAll(state, {lib.paths["empty.wav"]}) && !state.waveformRebuildActive,
          "a) when the rebuild ends the held row asks again");
#endif

    retireDisk(disk, worker);
    g_appState = nullptr;
}

// b) In normal browsing the worker is throttled to one active job. One file
//    whose read never comes back must not keep the stored minis of the other
//    visible rows from coming back, even rows already queued for decoding.
void testStuckFileDoesNotHideStoredMinis() {
    Library lib("stuck");
    check(lib.open() && lib.add("stuck.wav", false) && lib.add("stored_a.wav", true) &&
              lib.add("stored_b.wav", true) && lib.add("stored_queued.wav", true),
          "b) fixture library opens");
    HangingDisk* disk = installDisk({"stuck.wav"});

    AppState state;
    g_appState = &state;
    WaveformWorker worker;
    worker.start(&lib.db, 2);
    worker.setThrottleMode(true);
    check(worker.submitVisibleRequest(lib.paths["stuck.wav"]), "b) the stuck file is asked for");
    check(waitUntilStuck(*disk), "b) its read does not come back");
    // Queued for decoding behind the stuck file, but its mini is stored.
    worker.submitVisibleRequest(lib.paths["stored_queued.wav"]);

    const bool queuedLookupAccepted = worker.submitVisibleCacheRequest(lib.paths["stored_queued.wav"]);
    worker.submitVisibleCacheRequest(lib.paths["stored_a.wav"]);
    worker.submitVisibleCacheRequest(lib.paths["stored_b.wav"]);
    // A file outside the library (folder browsing): its stored waveform is keyed
    // by the file's size and date, which needs the disk, so it is left to the
    // decode lane. Submitted last, the lookup lane meets it first.
    const fs::path outside = lib.root / "outside_library.wav";
    writeToneWav(outside, 96000);
    worker.submitVisibleCacheRequest(outside.u8string());
    const auto got = collect(worker,
        {lib.paths["stored_a.wav"], lib.paths["stored_b.wav"], lib.paths["stored_queued.wav"]},
        std::chrono::milliseconds(3000));
    check(shows(got, lib.paths["stored_a.wav"]) && shows(got, lib.paths["stored_b.wav"]),
          "b) other stored minis come back while one file is stuck");
    check(queuedLookupAccepted && shows(got, lib.paths["stored_queued.wav"]),
          "b) a row already queued for decoding still gets its stored mini");
    check(worker.pendingCount() >= 1, "b) the stuck file still holds the decode slot");
#ifndef HARKEN_MINI_BUSY_BASELINE
    const auto outsideGot = collect(worker, {outside.u8string()}, std::chrono::milliseconds(300));
    check(outsideGot.empty() && worker.pendingCount() >= 2,
          "b) a file outside the library waits on the decode lane, not the lookup lane");
#endif

    retireDisk(disk, worker);
    g_appState = nullptr;
}

// c) Rows that failed or missed while a scan held the disk ask again once the
//    user pauses the scan and keeps what it found, and get the stored mini.
void testPauseAndKeepRequestsVisibleRowsAgain() {
    Library lib("pause");
    check(lib.open() && lib.add("failed_during_scan.wav", true) &&
              lib.add("missed_during_scan.wav", true),
          "c) fixture library opens; the scan has since stored both minis");

    AppState state;
    g_appState = &state;
    const std::string failed = lib.paths["failed_during_scan.wav"];
    const std::string missed = lib.paths["missed_during_scan.wav"];
    state.waveformFailed.insert(failed);
    state.waveformMiniCacheMiss.insert(missed);
    state.addPendingWaveform(failed, true);
    state.addPendingWaveform(missed, true);
    std::string next;
    check(!state.popNextPendingWaveform(next), "c) before the pause both rows are blocked");

    state.requestPauseScanTask();
    state.addPendingWaveform(failed, true);
    state.addPendingWaveform(missed, true);
    check(popsAll(state, {failed, missed}), "c) after pause and keep the visible rows ask again");

    WaveformWorker worker;
    worker.start(&lib.db, 1);
    worker.setThrottleMode(true);
    worker.submitVisibleCacheRequest(failed);
    worker.submitVisibleCacheRequest(missed);
    const auto got = collect(worker, {failed, missed}, std::chrono::milliseconds(3000));
    check(shows(got, failed) && shows(got, missed), "c) and their stored minis come back");
    worker.stop();
    g_appState = nullptr;
}

#ifndef HARKEN_MINI_BUSY_BASELINE
void testFullRebuildRetainsOnlyItsOwnFailureDetails() {
    Library lib("rebuild_failure");
    if (!lib.open() || !lib.add("good.wav", false) || !lib.add("unreadable.wav", false)) {
        check(false, "full rebuild failure fixture opens");
        return;
    }
    const auto& good = lib.paths.at("good.wav");
    const auto& bad = lib.paths.at("unreadable.wav");
    { std::ofstream broken(bad, std::ios::binary | std::ios::trunc); broken << "not audio"; }

    AppState state;
    state.waveformRebuildActive = true;
    state.waveformRebuildFullMode = true;
    WaveformWorker worker;
    worker.start(&lib.db, 1);
    check(worker.submitFullRebuildRequest(good, lib.ids.at("good.wav"), true) &&
          worker.submitFullRebuildRequest(bad, lib.ids.at("unreadable.wav"), true),
          "full rebuild queues both files");
    const auto results = collect(worker, {good, bad}, std::chrono::milliseconds(5000));
    worker.stop();
    const auto failure = results.find(bad);
    check(results.count(good) && results.at(good).success &&
          failure != results.end() && !failure->second.success &&
          !failure->second.errorCode.empty(), "full rebuild delivers one success and one read failure");
    if (failure == results.end()) return;

    aura::waveform_rebuild::WaveformRebuildRuntimeState runtime;
    for (const auto& [path, result] : results) runtime.RecordFailure(state, result);
    auto unrelated = failure->second;
    unrelated.fullRebuild = false;
    runtime.RecordFailure(state, unrelated);
    auto cancelled = failure->second;
    cancelled.errorCode = "cancelled";
    runtime.RecordFailure(state, cancelled);
    check(state.waveformRebuildFailed == 1, "only the rebuild's failed result contributes to progress");

    runtime.Complete(state);
    check(!state.waveformRebuildActive && state.waveformRebuildFailures.size() == 1 &&
          state.waveformRebuildFailures.front() == std::make_pair(bad, failure->second.errorCode),
          "completed rebuild retains the exact failed path and reason");
    runtime.RecordFailure(state, failure->second);
    check(state.waveformRebuildFailures.size() == 1, "results after completion do not change the report");
    runtime.Reset(state, false);
    check(state.waveformRebuildFailures.empty(), "reset clears the previous report before the next run");
    runtime.Complete(state);
    check(state.waveformRebuildFailures.empty(), "a clean run has no failure report");
}
#endif

void testFallbackCacheKeepsVisibleMinisWhenFull() {
    AppState state;
    auto& cache = state.waveformCache;
    const std::string similar = "aaa-similar.wav";
    const std::string mainRow = "aab-list.wav";
    state.previousVisibleFilePaths.insert(similar); // Floating table draws after the early drain.
    state.visibleFilePaths.insert(mainRow);
    cache.emplace(similar, WaveformData{});
    cache.emplace(mainRow, WaveformData{});
    for (int i = 2; i < AppState::MAX_WAVEFORM_CACHE_SIZE; ++i)
        cache.emplace("old-" + std::to_string(i), WaveformData{});

    for (int frame = 0; frame < 20; ++frame) {
        aura::waveform::EvictFallbackMiniWaveform(state);
        cache.emplace("new-" + std::to_string(frame), WaveformData{});
        if (cache.size() != AppState::MAX_WAVEFORM_CACHE_SIZE ||
            cache.count(similar) == 0 || cache.count(mainRow) == 0) {
            check(false, "visible similar and main-list waves stay cached at capacity");
            return;
        }
    }
    check(true, "visible similar and main-list waves stay cached through 20 insertions");

    cache.clear();
    aura::waveform::EvictFallbackMiniWaveform(state);
    cache.emplace(similar, WaveformData{});
    aura::waveform::EvictFallbackMiniWaveform(state);
    check(cache.empty(), "fallback remains bounded when no non-visible entry exists");
}

// BUG-20261224-SHORT-CLIP-EXIT-HANG：0.05 秒素材解码出的采样数少于主波形请求的格数。
// 请求必须算作已完成，否则波形线程一直重解码并查库，关闭时撞上已关掉的数据库而退不出去。
void testShortClipDetailRequestCompletes() {
    const fs::path wav = fs::temp_directory_path() / "harken_short_clip_detail.wav";
    writeToneWav(wav, 2400);  // 0.05 s at 48 kHz, fewer than the requested 3000 peaks
    {
        AudioEngine engine;
        if (!engine.initialize()) {
            std::cout << "Short-clip detail check skipped: no audio output device" << std::endl;
        } else {
            check(engine.loadFile(wav.u8string()), "short clip loads");
            engine.requestWaveformDetail(3000);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (engine.isWaveformDetailPending() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            check(!engine.isWaveformDetailPending(), "detail request for a 0.05 s clip completes");
            engine.shutdown();
        }
    }
    std::error_code ignored;
    fs::remove(wav, ignored);
}

}  // namespace

int main() {
    testFallbackCacheKeepsVisibleMinisWhenFull();
    testShortClipDetailRequestCompletes();
    testRebuildKeepsStoredMinisVisible();
    testStuckFileDoesNotHideStoredMinis();
    testPauseAndKeepRequestsVisibleRowsAgain();
#ifndef HARKEN_MINI_BUSY_BASELINE
    testFullRebuildRetainsOnlyItsOwnFailureDetails();
#endif
    if (g_failures == 0) {
        std::cout << "All mini-waveform-while-busy checks passed" << std::endl;
        return 0;
    }
    std::cerr << g_failures << " check(s) failed" << std::endl;
    return 1;
}
