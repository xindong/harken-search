#pragma once

#include "clippackage/ClipPackageFormat.h"
#include <array>
#include <cstddef>

struct AppState;
struct SearchFilter;

namespace aura::search {

inline constexpr std::array<const char*, 9> kAudioFormatFilters = {
    "", "WAV", "MP3", "FLAC", "OGG", "AIFF", "M4A", "WV", harken::clippackage::Format
};

constexpr std::size_t AudioFormatFilterCount() {
    return kAudioFormatFilters.size() - (harken::clippackage::AppEnabled ? 0 : 1);
}

constexpr const char* AudioFormatFilterAt(int index) {
    return index > 0 && static_cast<std::size_t>(index) < AudioFormatFilterCount()
        ? kAudioFormatFilters[static_cast<std::size_t>(index)]
        : kAudioFormatFilters.front();
}

SearchFilter BuildCurrentDbFilter(const AppState& state);

}  // namespace aura::search
