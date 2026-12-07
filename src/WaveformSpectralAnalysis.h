#pragma once

#include "WaveformSpectralColor.h"

#include <atomic>
#include <future>
#include <string>

namespace WaveformSpectralColor {

class AnalysisCache {
public:
    ~AnalysisCache() { cancel_.store(true, std::memory_order_relaxed); }

    const Timeline* Update(const std::string& path, uint64_t loadGeneration, bool mono, int channelSolo);
    bool IsPending() const noexcept { return !path_.empty() && (!attempted_ || future_.valid()); }
    const PaletteTable& Colors(PaletteRange range, uint32_t baseColor, bool lightSurface) noexcept;

private:
    std::string path_;
    uint64_t loadGeneration_ = 0;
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
