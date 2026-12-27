#pragma once

#include <algorithm>
#include <atomic>

namespace harken::frame {

// Windows sleeps in its message loop. Cocoa uses the same delays as minimum
// timer intervals, so neither host needs to block the other's input model.
enum class Pace { Active, Interaction, RecentInput, ScanCompletion, Busy, VisibleIdle, Background, ForegroundIdle };

struct Decision {
    Pace pace;
    int delayMs;
};

constexpr Decision Decide(bool focused, bool visible, bool playing, bool scanCompletion,
                          bool pending, double idleSeconds, double interactionSeconds) {
    if (focused) {
        if (!playing && !pending && !scanCompletion && idleSeconds > 2.0)
            return {Pace::ForegroundIdle, 66};
        return {Pace::Active, 0};
    }
    if (interactionSeconds < 0.5) return {Pace::Interaction, 16};
    if (visible && idleSeconds < 2.0) return {Pace::RecentInput, 16};
    if (scanCompletion) return {Pace::ScanCompletion, 16};
    if (pending) return {Pace::Busy, 33};
    if (visible) return {Pace::VisibleIdle, 66};
    return {Pace::Background, playing ? 66 : 250};
}

template<class State>
bool HasPendingWork(State& state) {
    return state.audioEngine.isWaveformDetailPending()
        || state.pendingSearchRequestId != 0
        || state.isScanning.load(std::memory_order_relaxed)
        || state.waveformRebuildActive
        || state.dbSwitchSettleFramesRemaining > 0
        || state.coverWall.entriesInFlight
        || state.coverWall.foldersInFlight
        || state.coverWall.loading
        || state.coverWall.preloadInFlight;
}

constexpr int SwapInterval(int fpsLimit) {
    return fpsLimit == 0 || fpsLimit >= 120 ? 0 : 1;
}

constexpr double TimerInterval(int fpsLimit, int displayHz, int delayMs) {
    const int hz = fpsLimit > 0 ? fpsLimit : (displayHz > 0 ? displayHz : 60);
    return (std::max)(1.0 / hz, delayMs / 1000.0);
}

} // namespace harken::frame
