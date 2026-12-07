#pragma once

#include "WaveformSpectralColor.h"

#include <atomic>
#include <future>
#include <string>

struct AudioFileInfo;

namespace WaveformSpectralColor {

class AnalysisCache {
public:
    ~AnalysisCache() { cancel_.store(true, std::memory_order_relaxed); }

    const Timeline* Update(const AudioFileInfo* file, uint64_t loadGeneration,
                           bool mono, int channelSolo, bool enabled, bool waveformReady);
    const PaletteTable& Colors(PaletteRange range, uint32_t baseColor, bool lightSurface) noexcept;

private:
    std::string path_;
    uint64_t loadGeneration_ = 0;
    uint64_t totalFrames_ = 0;
    uint32_t sampleRate_ = 0;
    bool mono_ = false;
    int channelSolo_ = 0;
    bool attempted_ = false;
    Timeline timeline_;

    PaletteRange range_;
    uint32_t baseColor_ = 0;
    bool lightSurface_ = false;
    bool hasTable_ = false;
    PaletteTable colors_{};

    std::atomic_bool cancel_{false};
    std::future<Timeline> future_;
};

}
