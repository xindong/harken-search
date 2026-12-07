#pragma once

#include "Draft.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace harken::clippackage {

// Most sounds one package takes; each becomes a track of its own.
inline constexpr std::size_t MaxPackLayers = 64;

// A sound file that becomes one track. `name` is the UTF-8 track and event name.
struct PackSource {
    std::filesystem::path file;
    std::string name;
};

// Decoded audio of one track: interleaved stereo at the package sample rate.
struct PackLayer {
    std::string name;
    std::vector<float> stereo;
    std::size_t startFrames = 0;
};

struct PackTrack {
    std::string name;
    std::vector<PackLayer> clips;
};

enum class PackResult {
    Ok,
    Cancelled,
    NoSources,
    TooManySources,
    // `detail` names the source that could not be decoded.
    DecodeFailed,
    // `detail` names the source whose audio exceeds what a package member
    // holds, or with which the package exceeds its total length.
    TooLong,
    EncodeFailed,
    WriteFailed,
    DestinationExists,
};

struct PackOutcome {
    PackResult result = PackResult::Ok;
    std::string detail;
};

// Writes a new package in which every layer plays from its first frame at the
// start of the timeline, together with a WAVE mix preview of all layers. The
// destination is replaced only after the whole package has been written.
PackOutcome WritePackage(const std::filesystem::path &destination, const std::string &title, uint32_t rate,
                         const std::vector<PackLayer> &layers, const std::function<bool()> &cancelled = {});

// Decodes the sources and writes them as one package. Sources keep the highest
// sample rate among them; mono and multichannel audio is converted to stereo.
PackOutcome PackFiles(const std::filesystem::path &destination, const std::string &title,
                      const std::vector<PackSource> &sources, const std::function<bool()> &cancelled = {});

PackOutcome WriteArrangement(const std::filesystem::path& destination, const std::string& title,
                             uint32_t rate, const std::vector<PackTrack>& tracks,
                             const std::function<bool()>& cancelled = {});
PackOutcome PackDraft(const std::filesystem::path& destination, const DraftContent& content,
                      const std::function<bool()>& cancelled = {}, std::uint32_t sampleRate = 0);
bool WriteDraftPreview(const std::filesystem::path& destination, const DraftContent& content);
DraftTime ProbeDraftSource(const std::filesystem::path& source);

} // namespace harken::clippackage
