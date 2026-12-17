#pragma once

#include "History.h"

#include <atomic>
#include <string>

namespace harken::loopback {

constexpr unsigned kExportRate = 48000;
constexpr Frame kMaxWavFrames = (2ULL * 1024 * 1024 * 1024 - 128) / 6;

struct ExportResult {
    std::vector<std::filesystem::path> files;
    std::string error;
};

// What does not fit into 2 GB becomes several files. With `whole` it stays one, then as Wave64:
// Harken reads that, many other programs do not.
ExportResult ExportWave(const Clip& clip, const std::filesystem::path& destination,
                        Frame maxPartFrames = kMaxWavFrames,
                        const std::atomic_bool* cancelled = nullptr, bool whole = false);

}
