#pragma once

#include "../WaveformExtractor.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace harken::clippackage {

// One audio event placed on a track. Times are seconds on the package timeline.
struct Event {
    std::string name;
    double start = 0;
    double duration = 0;
    // Envelope of the source audio this event plays, in the same layout the
    // list mini waveform uses (signed max/min and RMS per bucket). `ok` stays
    // false when the played range of the source could not be confirmed.
    WaveformExtractResult waveform;
    std::string sourceResource;
    int64_t sourceStart = -1;
    uint32_t sourceRate = 0;
    std::vector<std::pair<double, double>> fadeIn, fadeOut;
    bool inverted = false;
    bool canRender = true;
};

struct Track {
    std::string name;
    std::vector<Event> events;
    bool complete = true;
    std::string auditionSource;
};

struct Timeline {
    std::vector<Track> tracks;
    double duration = 0;
    // Some tracks or events use a layout this reader does not interpret.
    bool incomplete = false;
    bool hasPreview = false;
};

// Reads the track arrangement of a package. Throws std::runtime_error when the
// package has no readable arrangement or `cancelled` reports true.
Timeline ReadTimeline(const std::filesystem::path &path, const std::function<bool()> &cancelled = {});

bool CanSolo(const Track &track, double duration);
bool RenderSolo(const std::filesystem::path &package, const Track &track, double duration,
                const std::filesystem::path &destination);
// The caller owns the private directory and the lifetime of the returned WAV.
std::filesystem::path ExtractOriginalWave(const std::filesystem::path &package, const std::string &resource,
                                          const std::filesystem::path &directory);

} // namespace harken::clippackage
