#include "AudioEngine.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

template <typename Predicate>
bool waitFor(Predicate ready, std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(1ms);
    } while (Clock::now() < deadline);
    return false;
}

enum class StopAction { None, Replay, SeekAndReplay, Seek, WaveformClick };

bool probeImmediateStopReset(AudioEngine& engine) {
    engine.setFadeInOutEnabled(false);
    engine.setFadeInOutMs(60);
    engine.stop();
    engine.seekToPosition(0.65f);
    engine.play();
    if (!waitFor([&] { return engine.isPlaying() && engine.getPlaybackPosition() >= 0.64f; },
                 500ms)) {
        std::cerr << "FAIL: playback did not reach the starting position with fade disabled\n";
        return false;
    }

    engine.stop();
    const bool playing = engine.isPlaying();
    const float position = engine.getPlaybackPosition();
    const bool passed = !playing && position == 0.0f;
    std::cout << (passed ? "PASS" : "FAIL") << " fade_disabled"
              << " playing_after_stop=" << playing << " cursor_after_stop=" << position << '\n';
    return passed;
}

bool probeStopReset(AudioEngine& engine, int fadeMs, StopAction action) {
    const bool seek = action == StopAction::Seek || action == StopAction::SeekAndReplay ||
                      action == StopAction::WaveformClick;
    const bool restart = action == StopAction::Replay || action == StopAction::SeekAndReplay;
    constexpr float oldPosition = 0.65f;
    constexpr float seekPosition = 0.25f;
    const float expected = seek ? seekPosition : 0.0f;
    engine.setFadeInOutEnabled(false);
    engine.stop();
    engine.seekToPosition(oldPosition);
    engine.play();
    if (!waitFor([&] { return engine.isPlaying() && engine.getPlaybackPosition() >= oldPosition - 0.01f; },
                 500ms)) {
        std::cerr << "FAIL: playback did not reach the starting position\n";
        return false;
    }

    engine.setFadeInOutMs(fadeMs);
    engine.setFadeInOutEnabled(true);
    engine.stop();
    if (action == StopAction::None) {
        const float positionDuringFade = engine.getPlaybackPosition();
        if (engine.isPlaying() && positionDuringFade < oldPosition - 0.01f) {
            std::cerr << "FAIL: cursor reset before the stop fade completed\n";
            return false;
        }
    } else if (!engine.isPlaying()) {
        std::cerr << "FAIL: missed the active stop fade\n";
        return false;
    }
    if (action == StopAction::WaveformClick) {
        // Clicking outside the old selection clears it before committing the seek.
        engine.clearInOutPoints();
        engine.stopRegionPlaybackMode();
    }
    if (seek) engine.seekToPosition(seekPosition);
    if (restart) {
        if (!engine.isPlaying()) {
            std::cerr << "FAIL: fade elapsed before restart\n";
            return false;
        }
        engine.play();
    }

    float observed = -1.0f;
    const bool reached = waitFor([&] {
        if (engine.isPlaying() != restart) return false;
        observed = engine.getPlaybackPosition();
        return std::abs(observed - expected) < (restart ? 0.035f : 0.001f);
    }, 250ms);

    std::this_thread::sleep_for(std::chrono::milliseconds(fadeMs) + 40ms);
    const bool stillPlaying = engine.isPlaying();
    const float settled = engine.getPlaybackPosition();
    const bool settledCorrectly = restart
        ? settled > observed && settled < expected + 0.06f
        : std::abs(settled - expected) < 0.001f;
    const bool passed = reached && stillPlaying == restart && settledCorrectly;
    std::cout << (passed ? "PASS" : "FAIL") << " fade_ms=" << fadeMs
              << " seek=" << seek << " restart=" << restart
              << " waveform_click=" << (action == StopAction::WaveformClick)
              << " expected=" << expected
              << " observed=" << observed << " settled=" << settled
              << " playing_after_deadline=" << stillPlaying << '\n';
    return passed;
}
}

int RunMacAudioStopResetProbe(AudioEngine& engine) {
    bool passed = probeImmediateStopReset(engine);
    for (const int fadeMs : {12, 60}) {
        passed = probeStopReset(engine, fadeMs, StopAction::None) && passed;
        passed = probeStopReset(engine, fadeMs, StopAction::Replay) && passed;
        passed = probeStopReset(engine, fadeMs, StopAction::SeekAndReplay) && passed;
        passed = probeStopReset(engine, fadeMs, StopAction::Seek) && passed;
    }
    passed = probeStopReset(engine, 60, StopAction::WaveformClick) && passed;
    engine.setFadeInOutEnabled(false);
    engine.stop();
    return passed ? 0 : 1;
}
