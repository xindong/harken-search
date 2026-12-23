#include "src/WaveformRebuildRecordWorkflow.h"

#include "src/WaveformExtractor.h"
#include "src/WaveformRebuildEta.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

bool Database::upsertWaveformCacheStateByPath(
    const std::string&,
    const std::string&,
    const std::string&,
    int,
    const std::string&) {
    return true;
}

std::string WaveformExtractor::BuildCacheKey(
    const std::string& filePath,
    uint64_t fileSize,
    int64_t fileMtime,
    int,
    int) {
    return filePath + ":" + std::to_string(fileSize) + ":" +
        std::to_string(fileMtime);
}

bool WaveformWorker::submitFullRebuildRequest(const std::string&, int64_t, bool) {
    return true;
}

bool WaveformWorker::submitVisibleRequest(const std::string&) {
    return true;
}

bool WaveformWorker::submitDetailRequest(const std::string&, int64_t) {
    return true;
}

namespace {

using aura::waveform_rebuild::WaveformRebuildRecordOutcome;
using aura::waveform_rebuild::WaveformRebuildRecordRequest;
using aura::waveform_rebuild::WaveformRebuildRecordState;

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (condition) {
        std::printf("PASS: %s\n", message);
    } else {
        std::printf("FAIL: %s\n", message);
        ++g_failures;
    }
}

class FakeFailureSink final
    : public aura::waveform_rebuild::WaveformRebuildFailureSink {
public:
    std::vector<std::string>& trace;

    explicit FakeFailureSink(std::vector<std::string>& value)
        : trace(value) {}

    void persistPreviousFailure(
        const AudioRecord& record,
        const char* reason) override {
        trace.push_back(
            "failure:" + std::to_string(record.id) + ":" + reason);
    }
};

class FakeSubmissionPort final
    : public aura::waveform_rebuild::WaveformRebuildSubmissionPort {
public:
    std::vector<std::string>& trace;
    bool accepted = false;

    explicit FakeSubmissionPort(std::vector<std::string>& value)
        : trace(value) {}

    bool submitFull(const std::string& filePath, int64_t fileId, bool miniOnly) override {
        trace.push_back(std::string(miniOnly ? "fullMini:" : "fullDetail:") +
                        filePath + ":" + std::to_string(fileId));
        return accepted;
    }

    bool submitMini(const std::string& filePath) override {
        trace.push_back("mini:" + filePath);
        return accepted;
    }

    bool submitDetail(
        const std::string& filePath,
        int64_t fileId) override {
        trace.push_back(
            "detail:" + filePath + ":" + std::to_string(fileId));
        return accepted;
    }
};

AudioRecord Record(int64_t id, const char* path) {
    AudioRecord record;
    record.id = id;
    record.filePath = path;
    record.fileSize = 2048;
    record.fileMtime = 123456;
    return record;
}

WaveformRebuildRecordState InitialState(int index = 1) {
    return {index, 10, 20, 2, 3, 4};
}

WaveformRebuildRecordRequest Request(
    const std::vector<AudioRecord>& batch,
    WaveformRebuildRecordState state,
    bool fullMode = false,
    bool incrementalMiniOnly = false,
    bool batchMiniOnly = false) {
    return {batch,
            state,
            fullMode,
            incrementalMiniOnly,
            batchMiniOnly};
}

}  // namespace

int main() {
    using aura::waveform_rebuild::ProcessNextWaveformRebuildRecord;

    const std::vector<AudioRecord> batch{
        Record(11, "first.wav"),
        Record(42, "path.wav")};

    {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        std::set<int64_t> queued;
        std::set<std::string> previous;
        const auto result = ProcessNextWaveformRebuildRecord(
            failure,
            submission,
            queued,
            previous,
            Request(batch, InitialState(2)));
        Check(result.outcome == WaveformRebuildRecordOutcome::NoRecord,
              "out-of-range batch index reports no record");
        Check(result.state.batchIndex == 2 && result.state.offset == 10 &&
                  result.state.progress == 20 && result.state.failed == 2 &&
                  result.state.skipped == 3 && result.state.pending == 4,
              "no-record preserves the complete input state");
        Check(queued.empty() && trace.empty(),
              "no-record suppresses queued-ID mutation and both ports");
    }

    {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        std::set<int64_t> queued{42};
        std::set<std::string> previous;
        const auto result = ProcessNextWaveformRebuildRecord(
            failure,
            submission,
            queued,
            previous,
            Request(batch, InitialState()));
        Check(result.outcome == WaveformRebuildRecordOutcome::Duplicate,
              "queued ID reports duplicate");
        Check(result.state.batchIndex == 2 && result.state.offset == 11 &&
                  result.state.progress == 20 && result.state.failed == 2 &&
                  result.state.skipped == 3 && result.state.pending == 4,
              "duplicate advances position but no accounting counter");
        Check(queued.size() == 1 && trace.empty(),
              "duplicate suppresses both ports and retains the queued set");
    }

    {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        std::set<int64_t> queued;
        std::set<std::string> previous{"path.wav"};
        const auto result = ProcessNextWaveformRebuildRecord(
            failure,
            submission,
            queued,
            previous,
            Request(batch, InitialState(), false, true, false));
        Check(result.outcome ==
                  WaveformRebuildRecordOutcome::PreviousFailurePersisted,
              "known incremental failure reports persistence");
        Check(result.state.batchIndex == 2 && result.state.offset == 11 &&
                  result.state.progress == 21 && result.state.failed == 3 &&
                  result.state.skipped == 3 && result.state.pending == 4,
              "known failure advances progress and failed only");
        Check(queued.count(42) == 1 && trace.size() == 1 &&
                  trace[0] ==
                      "failure:42:foreground_mini_rebuild_previous_failure",
              "known failure queues ID, keeps reason, and suppresses submission");
    }

    {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        submission.accepted = true;
        std::set<int64_t> queued;
        std::set<std::string> previous;
        const auto result = ProcessNextWaveformRebuildRecord(
            failure,
            submission,
            queued,
            previous,
            Request(batch, InitialState()));
        Check(result.outcome == WaveformRebuildRecordOutcome::Submitted,
              "accepted detail request reports submitted");
        Check(result.state.progress == 21 && result.state.pending == 5 &&
                  result.state.failed == 2 && result.state.skipped == 3,
              "accepted detail increments progress and pending only");
        Check(trace == std::vector<std::string>{"detail:path.wav:42"},
              "detail request preserves path and file ID");
    }

    {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        submission.accepted = true;
        std::set<int64_t> queued;
        std::set<std::string> previous;
        const auto result = ProcessNextWaveformRebuildRecord(
            failure,
            submission,
            queued,
            previous,
            Request(batch, InitialState(), false, false, true));
        Check(result.outcome == WaveformRebuildRecordOutcome::Submitted &&
                  result.state.pending == 5,
              "accepted mini request increments pending");
        Check(trace == std::vector<std::string>{"mini:path.wav"},
              "mini batch preserves the path-only route");
    }

    {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        std::set<int64_t> queued;
        std::set<std::string> previous;
        const auto result = ProcessNextWaveformRebuildRecord(
            failure,
            submission,
            queued,
            previous,
            Request(batch, InitialState()));
        Check(result.outcome == WaveformRebuildRecordOutcome::Rejected,
              "rejected worker request reports rejected");
        Check(result.state.progress == 21 && result.state.skipped == 4 &&
                  result.state.pending == 4 && result.state.failed == 2,
              "rejection increments progress and skipped only");
        Check(trace == std::vector<std::string>{"detail:path.wav:42"},
              "rejection still calls exactly one selected route");
    }

    for (const bool miniOnly : {false, true}) {
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        submission.accepted = true;
        std::set<int64_t> queued;
        const std::set<std::string> previous{"path.wav"};
        const auto result = ProcessNextWaveformRebuildRecord(
            failure, submission, queued, previous,
            Request(batch, InitialState(), true, false, miniOnly));
        Check(result.outcome == WaveformRebuildRecordOutcome::Submitted,
              "full rebuild retries a previously failed file");
        const std::vector<std::string> expected{
            miniOnly ? "fullMini:path.wav:42" : "fullDetail:path.wav:42"};
        Check(trace == expected, "full rebuild forces the chosen cache mode");
    }

    // BUG-20261221-FULL-REBUILD-SLOW: a full rebuild holds files that failed
    // before until every other file is done, and then still does them.
    {
        const std::vector<AudioRecord> library{
            Record(1, "a.wav"), Record(2, "bad.wav"), Record(3, "b.wav"), Record(4, "c.wav")};
        const std::set<int64_t> knownBad{2};
        std::vector<AudioRecord> deferred;
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        submission.accepted = true;
        std::set<int64_t> queued;
        const std::set<std::string> previous;
        WaveformRebuildRecordState state{0, 0, 0, 0, 0, 0};
        int deferredOutcomes = 0;
        for (size_t i = 0; i < library.size(); ++i) {
            auto request = Request(library, state, true, false, false);
            request.deferIds = &knownBad;
            request.deferred = &deferred;
            const auto result = ProcessNextWaveformRebuildRecord(failure, submission, queued, previous, request);
            if (result.outcome == WaveformRebuildRecordOutcome::Deferred) ++deferredOutcomes;
            state = result.state;
        }
        Check(deferredOutcomes == 1 && deferred.size() == 1 && deferred[0].id == 2,
              "a file that failed before is held back");
        Check(trace == std::vector<std::string>{"fullDetail:a.wav:1", "fullDetail:b.wav:3", "fullDetail:c.wav:4"},
              "every other file is submitted first, in library order");
        Check(state.progress == 3 && state.offset == 4 && state.batchIndex == 4,
              "the held-back file moves the cursor but is not counted as done yet");

        // Deferred pass: the pump hands the held-back files over as the batch
        // and no longer passes the known-bad set.
        WaveformRebuildRecordState tail{0, state.offset, state.progress, state.failed, state.skipped, state.pending};
        const auto result = ProcessNextWaveformRebuildRecord(
            failure, submission, queued, previous, Request(deferred, tail, true, false, false));
        Check(result.outcome == WaveformRebuildRecordOutcome::Submitted && trace.back() == "fullDetail:bad.wav:2",
              "the held-back file is still rebuilt, after all the others");
        Check(result.state.progress == 4, "progress reaches the library total");
    }

    {
        // Not a full rebuild: the held-back list is ignored.
        const std::set<int64_t> knownBad{42};
        std::vector<AudioRecord> deferred;
        std::vector<std::string> trace;
        FakeFailureSink failure(trace);
        FakeSubmissionPort submission(trace);
        submission.accepted = true;
        std::set<int64_t> queued;
        const std::set<std::string> previous;
        auto request = Request(batch, InitialState(), false, false, false);
        request.deferIds = &knownBad;
        request.deferred = &deferred;
        const auto result = ProcessNextWaveformRebuildRecord(failure, submission, queued, previous, request);
        Check(result.outcome == WaveformRebuildRecordOutcome::Submitted && deferred.empty(),
              "only a full rebuild holds files back");
    }

    {
        using aura::waveform_rebuild::EstimateWaveformRebuildPace;
        const auto early = EstimateWaveformRebuildPace(2, 100, 3.0);
        Check(!early.remainingSeconds.has_value(), "no time estimate from the first few files");
        const auto pace = EstimateWaveformRebuildPace(60, 2533, 120.0);
        Check(pace.filesPerMinute == 30.0, "pace is files per minute");
        Check(pace.remainingSeconds.has_value() && *pace.remainingSeconds == 2473.0 * 2.0,
              "remaining time follows the pace so far");
        const auto done = EstimateWaveformRebuildPace(100, 100, 60.0);
        Check(done.remainingSeconds.has_value() && *done.remainingSeconds == 0.0, "nothing left means no time left");
        Check(EstimateWaveformRebuildPace(0, 100, 60.0).filesPerMinute == 0.0, "nothing done yet has no pace");
    }

    std::printf(
        "\n=== Waveform Rebuild Record Workflow: %d failure(s) ===\n",
        g_failures);
    return g_failures == 0 ? 0 : 1;
}
