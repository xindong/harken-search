#pragma once

#include "Draft.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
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

struct PackageFileStamp {
    std::uintmax_t bytes;
    std::filesystem::file_time_type modified;

    bool operator==(const PackageFileStamp& other) const {
        return bytes == other.bytes && modified == other.modified;
    }
};

std::optional<PackageFileStamp> ReadPackageStamp(const std::filesystem::path& path);

struct PackOutcome {
    PackResult result = PackResult::Ok;
    std::string detail;
    std::optional<PackageFileStamp> writtenStamp{};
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
                      const std::function<bool()>& cancelled = {}, std::uint32_t sampleRate = 0,
                      std::optional<PackageFileStamp> openedStamp = {});
PackOutcome PrepareReaperMedia(DraftContent& content, const std::filesystem::path& directory,
                               std::vector<std::filesystem::path>& created,
                               const std::function<bool()>& cancelled, std::uint32_t sampleRate);

// Rebuilds an editable draft from a package: extracts its audio into
// `mediaDir` and restores tracks and clip positions from the arrangement the
// package already carries. Fades and gain are baked into the stored audio, so
// they are not restored as editable values.
std::optional<DraftContent> ReadDraftFromPackage(const std::filesystem::path& package,
                                                 const std::filesystem::path& mediaDir,
                                                 std::string* error = nullptr);
bool WriteDraftPreview(const std::filesystem::path& destination, const DraftContent& content);
DraftTime ProbeDraftSource(const std::filesystem::path& source);

} // namespace harken::clippackage
