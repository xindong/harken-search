#include "PlaybackHistoryStateAdapter.h"

#include <cstdint>
#include <iostream>
#include <set>
#include <string>

namespace {

struct CountingSink {
    int increments = 0;
    int updates = 0;
    std::int64_t lastIncrementId = 0;
    std::int64_t lastUpdateId = 0;

    bool incrementPlayCount(std::int64_t fileId) {
        ++increments;
        lastIncrementId = fileId;
        return true;
    }

    bool updateLastPlayed(std::int64_t fileId) {
        ++updates;
        lastUpdateId = fileId;
        return true;
    }
};

struct PlayedSink {
    std::set<std::string> played;
    std::set<std::int64_t> playedIds;
    int marks = 0;

    bool isPlayed(const std::string& path) const {
        return played.count(path) != 0;
    }

    void markPlayed(const std::string& path, std::int64_t id) {
        ++marks;
        played.insert(path);
        if (id > 0) playedIds.insert(id);
    }
};

bool Check(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "FAIL: " << message << '\n';
    return false;
}

}  // namespace

int main() {
    using aura::playback::PlayStatsEvent;
    using aura::playback::PlayStatsGate;
    using aura::playback::RecordSuccessfulPlayStats;

    PlayStatsGate gate;
    CountingSink sink;

    const PlayStatsEvent clickIntent{
        false, false, 11, 1};
    if (!Check(!RecordSuccessfulPlayStats(sink, gate, clickIntent),
               "click intent must not record play stats"))
        return 1;
    if (!Check(sink.increments == 0 && sink.updates == 0,
               "click intent must not touch play_count/last_played"))
        return 1;

    const PlayStatsEvent failedLoad{false, false, 11, 2};
    if (!Check(!RecordSuccessfulPlayStats(sink, gate, failedLoad),
               "failed load must not record play stats"))
        return 1;

    const PlayStatsEvent staleOrCancel{false, true, 11, 3};
    if (!Check(!RecordSuccessfulPlayStats(sink, gate, staleOrCancel),
               "stale/cancel pump must not record play stats"))
        return 1;

    const PlayStatsEvent unloadedFile{true, true, 0, 4};
    if (!Check(!RecordSuccessfulPlayStats(sink, gate, unloadedFile),
               "fileId<=0 must not record play stats"))
        return 1;

    const PlayStatsEvent loadedWithoutPlay{true, false, 11, 5};
    if (!Check(!RecordSuccessfulPlayStats(sink, gate, loadedWithoutPlay),
               "successful load without start of playback must not record"))
        return 1;

    const PlayStatsEvent success{true, true, 11, 6};
    if (!Check(RecordSuccessfulPlayStats(sink, gate, success),
               "successful start of playback must record once"))
        return 1;
    if (!Check(sink.increments == 1 && sink.updates == 1,
               "successful start must call incrementPlayCount and updateLastPlayed once"))
        return 1;
    if (!Check(sink.lastIncrementId == 11 && sink.lastUpdateId == 11,
               "successful start must record the loaded file id"))
        return 1;

    if (!Check(!RecordSuccessfulPlayStats(sink, gate, success),
               "the same successful load token must not double-count"))
        return 1;
    if (!Check(sink.increments == 1 && sink.updates == 1,
               "double consume of the same load must leave counters unchanged"))
        return 1;

    const PlayStatsEvent nextSuccess{true, true, 12, 7};
    if (!Check(RecordSuccessfulPlayStats(sink, gate, nextSuccess),
               "a later successful load must record again"))
        return 1;
    if (!Check(sink.increments == 2 && sink.updates == 2 &&
                   sink.lastIncrementId == 12,
               "next successful load must increment a different file"))
        return 1;

    // BUG-20261222-MAC-PLAYED-NAME-NOT-MARKED: a double-click in single-click
    // mode started playback through loadFileAsync(path, true) without the
    // click handler marking the row, so play_count went up while the list's
    // played colour (playedFiles) never changed. The load pump now marks it.
    using aura::playback::MarkStartedPlaybackPlayed;
    PlayedSink played;
    if (!Check(!MarkStartedPlaybackPlayed(played, false, "/lib/stone-impact.wav", 11),
               "a load that did not start playback must not mark the file"))
        return 1;
    if (!Check(!MarkStartedPlaybackPlayed(played, true, "", 11),
               "an empty loaded path must not be marked"))
        return 1;
    if (!Check(played.marks == 0 && played.played.empty(),
               "rejected loads must leave playedFiles empty"))
        return 1;
    if (!Check(MarkStartedPlaybackPlayed(played, true, "/lib/stone-impact.wav", 11),
               "a load that started playback must mark the file as played"))
        return 1;
    if (!Check(played.isPlayed("/lib/stone-impact.wav") && played.playedIds.count(11) == 1,
               "playedFiles must contain the file after playback starts"))
        return 1;
    if (!Check(!played.isPlayed("/lib/wind.wav"),
               "other rows must stay unplayed"))
        return 1;
    // Random play clears playedFileIds alone at the end of a round; replaying
    // a file whose path is still marked must write its id again.
    played.playedIds.clear();
    if (!Check(MarkStartedPlaybackPlayed(played, true, "/lib/stone-impact.wav", 11) &&
                   played.playedIds.count(11) == 1 && played.played.size() == 1,
               "replaying an already-marked path must record its id again"))
        return 1;
    if (!Check(MarkStartedPlaybackPlayed(played, true, "/browse/loose.wav", -1) &&
                   played.isPlayed("/browse/loose.wav") && played.playedIds.size() == 1,
               "a file outside the library is marked by path without an id"))
        return 1;

    std::cout << "PASS: play stats recorder\n";
    return 0;
}
