#pragma once

#include <cstdint>
#include <string>

struct AppState;

namespace aura::playback {

void MarkFilePlayed(
    AppState& state,
    const std::string& filePath,
    std::int64_t fileId);

void RecordFilePlayed(
    AppState& state,
    const std::string& filePath,
    std::int64_t fileId,
    bool addToHistory);

bool IsFilePlayed(const AppState& state, const std::string& filePath);

// Marks the file whose load just started playback as played, so the list's
// played colour follows the same event as the play_count write. Some start
// paths (a double-click in single-click mode, a single click in double-click
// mode) queue playback without reaching the click handler's mark. Leaves play
// history alone. Marks on every started load, even when the path is already
// marked: random play clears playedFileIds alone at the end of a round, so the
// id has to be written again. Returns true when the file was marked.
template <typename PlayedStateSink>
bool MarkStartedPlaybackPlayed(
    PlayedStateSink& sink,
    bool playbackStarted,
    const std::string& filePath,
    std::int64_t fileId) {
    if (!playbackStarted || filePath.empty()) return false;
    sink.markPlayed(filePath, fileId);
    return true;
}

// AppState binding for the hosts' load pump.
bool MarkStartedPlaybackPlayed(
    AppState& state,
    bool playbackStarted,
    const std::string& filePath,
    std::int64_t fileId);

struct PlayStatsEvent {
    bool loadSucceeded = false;
    bool playbackStarted = false;
    std::int64_t fileId = 0;
    std::uint64_t loadToken = 0;
};

struct PlayStatsGate {
    bool hasRecorded = false;
    std::uint64_t lastRecordedToken = 0;
};

template <typename PlayStatsSink>
bool RecordSuccessfulPlayStats(
    PlayStatsSink& sink,
    PlayStatsGate& gate,
    const PlayStatsEvent& event) {
    if (!event.loadSucceeded || !event.playbackStarted || event.fileId <= 0) {
        return false;
    }
    if (gate.hasRecorded && gate.lastRecordedToken == event.loadToken) {
        return false;
    }
    if (!sink.incrementPlayCount(event.fileId)) {
        return false;
    }
    sink.updateLastPlayed(event.fileId);
    gate.hasRecorded = true;
    gate.lastRecordedToken = event.loadToken;
    return true;
}

}  // namespace aura::playback
