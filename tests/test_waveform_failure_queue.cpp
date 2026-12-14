// Waveform failure persistence queue behaviour.
// Verifies that failure writes follow the mounted library binding and that a
// stopped worker drops queued failures instead of writing them late.

#include "AppState.h"
#include "AsyncWorker.h"
#include "Database.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

static bool check(bool condition, const char* label, int& failures) {
    std::cout << (condition ? "PASS" : "FAIL") << ": " << label << "\n";
    if (!condition) ++failures;
    return condition;
}

static fs::path makeTempRoot(const std::string& name) {
    fs::path root = fs::temp_directory_path() / ("aura_waveform_failure_queue_" + name);
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    return root;
}

static bool waitForFailureResult(WaveformWorker& worker, WaveformResult& out,
                                 std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::vector<WaveformResult> results;
    for (;;) {
        results.clear();
        worker.pollResults(results, 8);
        for (auto& result : results) {
            if (!result.success && result.failureObservedAt > 0) {
                out = result;
                return true;
            }
        }
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

static bool waitForFailedState(Database& db, const std::string& filePath,
                               WaveformCacheState& state, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (db.getWaveformCacheStateByPath(filePath, state) && state.status == "failed") return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

static int testWaveformFailureQueueFollowsWorkerBindingAndStop() {
    using namespace std::chrono_literals;
    int failures = 0;
    const fs::path root = makeTempRoot("binding");
    const fs::path firstPath = root / "queue_first.db";
    const fs::path secondPath = root / "queue_second.db";
    Database first;
    Database second;
    AudioRecord firstRecord;
    firstRecord.filePath = (root / "missing_first.wav").u8string();
    AudioRecord staleRecord;
    staleRecord.filePath = (root / "stale_reject.wav").u8string();
    AudioRecord sharedRecord;
    sharedRecord.filePath = (root / "shared_old_library.wav").u8string();
    AudioRecord secondRecord;
    secondRecord.filePath = (root / "missing_second.wav").u8string();
    if (!check(first.open(firstPath.u8string()) && first.addFile(firstRecord) &&
                   first.addFile(staleRecord) && first.addFile(sharedRecord) &&
                   second.open(secondPath.u8string()) && second.addFile(sharedRecord) &&
                   second.addFile(secondRecord),
               "failure queue fixtures index both libraries", failures)) {
        std::cerr << "queue fixture detail: " << first.getLastError() << " / "
                  << second.getLastError() << "\n";
        return failures;
    }

    WaveformCacheState state;
    WaveformWorker worker;
    worker.start(&first, 1);
    check(worker.submitVisibleRequest(firstRecord.filePath),
          "mounted worker accepts a request for a missing media file", failures);
    WaveformResult failure;
    check(waitForFailureResult(worker, failure, 8000ms),
          "worker reports a decode failure with its own observation time", failures);
    check(failure.failureBinding != 0,
          "a mounted decoder binds its failures to the current library", failures);
    worker.enqueueFailurePersistence(failure);
    check(waitForFailedState(first, firstRecord.filePath, state, 5000ms),
          "a queued failure reaches the sidecar database", failures);

    WaveformResult unbound = failure;
    unbound.filePath = staleRecord.filePath;
    unbound.failureBinding = 0;
    worker.enqueueFailurePersistence(unbound);
    std::this_thread::sleep_for(300ms);
    check(!(first.getWaveformCacheStateByPath(staleRecord.filePath, state) &&
            state.status == "failed"),
          "a result without a library binding never reaches the database", failures);

    worker.stop();
    WaveformResult afterStop = failure;
    afterStop.filePath = sharedRecord.filePath;
    worker.enqueueFailurePersistence(afterStop);
    std::this_thread::sleep_for(300ms);
    check(!(first.getWaveformCacheStateByPath(sharedRecord.filePath, state) &&
            state.status == "failed"),
          "a stopped worker discards queued failures instead of writing them late", failures);

    worker.start(&second, 1);
    worker.enqueueFailurePersistence(afterStop);
    std::this_thread::sleep_for(300ms);
    check(!(second.getWaveformCacheStateByPath(sharedRecord.filePath, state) &&
            state.status == "failed"),
          "a failure produced before rebinding cannot land in the newly mounted library", failures);

    check(worker.submitVisibleRequest(secondRecord.filePath),
          "rebound worker accepts a request in the new library", failures);
    WaveformResult reboundFailure;
    check(waitForFailureResult(worker, reboundFailure, 8000ms),
          "rebound worker reports its own decode failure", failures);
    worker.enqueueFailurePersistence(reboundFailure);
    check(waitForFailedState(second, secondRecord.filePath, state, 5000ms),
          "a rebound worker writes failures into the current library", failures);

    worker.stop();
    first.close();
    second.close();
    fs::remove_all(root);
    return failures;
}

static int testStoppedWorkerReturnsBackfillOwnership() {
    using namespace std::chrono_literals;
    int failures = 0;
    const auto waveformKind = aura::BackfillJobKind::WaveformL1Overview;
    const int waveformIndex = static_cast<int>(waveformKind);

    aura::BackfillQueue queue;
    queue.onDbOpened("backfill-ownership.db", 77);
    queue.enqueue(901, waveformKind, aura::BackfillPriority::RecentScan);

    WaveformWorker worker;
    // Repeated scan starts used to stop the worker and silently drop queued
    // backfill requests, leaving one in-flight ledger entry per scan. Return the
    // ownership every time and prove the ledger does not accumulate.
    for (int cycle = 0; cycle < 3; ++cycle) {
        aura::BackfillJob job{};
        check(queue.tryDequeueKind(waveformKind, job),
              "scan drain dequeues the waveform job", failures);
        const auto running = queue.snapshot();
        check(running.inFlight == 1 && running.inFlightByKind[waveformIndex] == 1,
              "dequeued waveform job is in flight", failures);

        worker.start(nullptr, 1);
        worker.setThrottleMode(true);
        check(worker.submitBackfillDetailRequest("ownership-return.wav", job),
              "throttled worker queues a backfill request", failures);
        check(worker.queuedBackfillCount() == 1,
              "queued backfill request is visible to its owner", failures);

        worker.stop();
        std::vector<aura::BackfillJob> stopped;
        check(worker.takeStoppedBackfillJobs(stopped) == 1,
              "stop hands the queued backfill request back", failures);
        check(stopped.size() == 1 && stopped[0].fileId == 901 &&
                  stopped[0].kind == waveformKind,
              "handed-back job keeps its identity", failures);
        for (const auto& stoppedJob : stopped) {
            queue.releaseInFlight(stoppedJob);
        }

        const auto released = queue.snapshot();
        check(released.inFlight == 0 &&
                  released.inFlightByKind[waveformIndex] == 0 &&
                  released.byKind[waveformIndex] == 1,
              "released job clears in-flight and returns to pending", failures);
        check(queue.itemState(901, waveformKind) == aura::BackfillItemState::Pending,
              "stopped job is claimable again", failures);
    }

    queue.shutdown();
    return failures;
}

static bool writeRebuildWav(const fs::path& path, bool lateSignal) {
    // PCM16 mono, 8 kHz, 8,000 frames.
    const unsigned char header[] = {
        'R', 'I', 'F', 'F', 0xA4, 0x3E, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
        0x40, 0x1F, 0, 0, 0x80, 0x3E, 0, 0, 2, 0, 16, 0,
        'd', 'a', 't', 'a', 0x80, 0x3E, 0, 0
    };
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    for (int frame = 0; frame < 8000; ++frame) {
        const bool active = (frame >= 4000) == lateSignal;
        const char sample[] = {0, static_cast<char>(active && frame % 2 ? 0x28 : 0)};
        out.write(sample, sizeof(sample));
    }
    return static_cast<bool>(out);
}

static int testFullRebuildOverwritesValidShapedMini() {
    using namespace std::chrono_literals;
    int failures = 0;
    const fs::path root = makeTempRoot("full_rebuild");
    const fs::path dbPath = root / "waveforms.db";
    Database db;
    if (!check(db.open(dbPath.u8string()) && db.usesAdaptiveMiniWaveform(),
               "new fixture uses adaptive mini waveforms", failures)) {
        return failures;
    }

    AppState scanState;
    g_appState = &scanState;
    WaveformWorker worker;
    worker.start(&db, 1);
    for (const auto mode : {WaveformCachePolicy::Mode::MiniAndMain,
                            WaveformCachePolicy::Mode::MiniOnly}) {
        const bool miniOnly = mode == WaveformCachePolicy::Mode::MiniOnly;
        check(db.setWaveformCacheMode(mode), "fixture cache mode is set", failures);
        std::vector<std::vector<float>> regenerated;
        const int fileCount = miniOnly ? 2 : 3;
        for (int index = 0; index < fileCount; ++index) {
            const bool overDetailLimit = index == 2;
            const auto name = std::to_string(static_cast<int>(mode)) + "-" + std::to_string(index) + ".wav";
            const fs::path path = root / name;
            AudioRecord record;
            record.filePath = path.u8string();
            record.durationSeconds = overDetailLimit ? 301.0 : 1.0;
            record.totalFrames = 8000;
            record.sampleRate = 8000;
            record.channels = 1;
            const std::vector<float> seededMini(512, 0.0f);
            if (!check(writeRebuildWav(path, index == 1) && db.addFile(record) &&
                           db.saveWaveformByPath(record.filePath, seededMini, -200.0f, 1),
                       "non-silent WAV has an existing shape-valid zero mini", failures)) {
                continue;
            }

            check(worker.submitVisibleRequest(record.filePath),
                  "normal browsing accepts the existing mini", failures);
            const auto waitForIdle = [&] {
                const auto deadline = std::chrono::steady_clock::now() + 8s;
                while (worker.pendingCount() > 0 && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(5ms);
                }
                return worker.pendingCount() == 0;
            };
            check(waitForIdle() && db.getWaveformByPath(record.filePath) == seededMini,
                  "normal browsing preserves the existing mini", failures);

            const auto indexed = db.getFileByPath(record.filePath);
            const bool deferRebuild = !miniOnly && index == 0;
            if (deferRebuild) scanState.scanPhase.store(AppState::ScanPhase::IncrementalScan);
            check(worker.submitFullRebuildRequest(record.filePath, indexed.id, miniOnly),
                  "full rebuild request accepted", failures);
            if (deferRebuild) {
                std::this_thread::sleep_for(200ms);
                check(worker.pendingCount() == 1 &&
                          db.getWaveformByPath(record.filePath) == seededMini,
                      "full rebuild waits while scan defers waveform writes", failures);
                scanState.scanPhase.store(AppState::ScanPhase::Idle);
            }
            check(waitForIdle(), "full rebuild worker drains", failures);
            const auto peaks = db.getWaveformByPath(record.filePath);
            check(std::any_of(peaks.begin(), peaks.end(), [](float peak) { return peak > 0.15f; }),
                  "full rebuild persists non-zero peaks from the source WAV", failures);
            check(db.hasWaveformDetailByPath(record.filePath) == (!miniOnly && !overDetailLimit),
                  "full rebuild honours the detail persistence policy", failures);
            regenerated.push_back(peaks);
        }
        check(regenerated.size() >= 2 && regenerated[0] != regenerated[1],
              "independent source envelopes yield distinct mini payloads", failures);
    }
    worker.stop();
    g_appState = nullptr;
    db.close();
    fs::remove_all(root);
    return failures;
}

int main() {
    std::cout << std::unitbuf;
    std::cout << "=== Waveform Failure Queue Tests ===\n";
    const int failures =
        testWaveformFailureQueueFollowsWorkerBindingAndStop() +
        testStoppedWorkerReturnsBackfillOwnership() +
        testFullRebuildOverwritesValidShapedMini();
    std::cout << "\n=== Waveform Failure Queue: " << failures << " failure(s) ===\n";
    return failures == 0 ? 0 : 1;
}
