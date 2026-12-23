#pragma once

// How fast a waveform rebuild is going and roughly how long it still needs.
// Pure arithmetic over counts and elapsed time, so it can be tested and logged.

#include <cstdint>
#include <optional>

namespace aura::waveform_rebuild {

struct WaveformRebuildPace {
    double filesPerMinute = 0.0;
    // Unknown until enough files are done to say anything useful.
    std::optional<double> remainingSeconds;
};

inline WaveformRebuildPace EstimateWaveformRebuildPace(std::int64_t done,
                                                       std::int64_t total,
                                                       double elapsedSeconds) {
    // Below this the first files (cold disk, first decoder setup) dominate.
    constexpr std::int64_t kMinimumFiles = 5;
    constexpr double kMinimumSeconds = 10.0;
    WaveformRebuildPace pace;
    if (done <= 0 || elapsedSeconds <= 0.0) return pace;
    pace.filesPerMinute = static_cast<double>(done) * 60.0 / elapsedSeconds;
    if (done < kMinimumFiles || elapsedSeconds < kMinimumSeconds) return pace;
    const std::int64_t left = total > done ? total - done : 0;
    pace.remainingSeconds = static_cast<double>(left) * elapsedSeconds / static_cast<double>(done);
    return pace;
}

}  // namespace aura::waveform_rebuild
