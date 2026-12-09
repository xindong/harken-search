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

bool probeStopReset(AudioEngine& engine, int fadeMs, bool seek, bool restart) {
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
    if (!engine.isPlaying()) {
        std::cerr << "FAIL: missed the active stop fade\n";
        return false;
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
              << " seek=" << seek << " restart=" << restart << " expected=" << expected
              << " observed=" << observed << " settled=" << settled
              << " playing_after_deadline=" << stillPlaying << '\n';
    return passed;
}
}

int RunMacAudioStopResetProbe(AudioEngine& engine) {
    bool passed = true;
    for (const int fadeMs : {12, 60}) {
        passed = probeStopReset(engine, fadeMs, false, true) && passed;
        passed = probeStopReset(engine, fadeMs, true, true) && passed;
        passed = probeStopReset(engine, fadeMs, true, false) && passed;
    }
    engine.setFadeInOutEnabled(false);
    engine.stop();
    return passed ? 0 : 1;
}
