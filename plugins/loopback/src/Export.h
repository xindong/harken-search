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

ExportResult ExportWave(const Clip& clip, const std::filesystem::path& destination,
                        Frame maxPartFrames = kMaxWavFrames,
                        const std::atomic_bool* cancelled = nullptr);

}
