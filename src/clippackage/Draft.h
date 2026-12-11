#pragma once

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace harken::clippackage {

using DraftTime = std::int64_t;
using ClipId = std::uint64_t;
inline constexpr DraftTime DraftSecond = 1000000;
inline constexpr DraftTime DraftTimeLimit = 24 * 60 * 60 * DraftSecond;
inline constexpr std::size_t DraftTrackLimit = 64;
inline constexpr std::size_t DraftClipLimit = 512;
// Deepest folder nesting a draft keeps; the top level is depth 0.
inline constexpr std::uint8_t DraftDepthLimit = 6;

// Fade curves follow the presets of Audacity's Adjustable Fade
// (plug-ins/adjustable-fade.ny): linear, S-curve, exponential (-60 dB),
// logarithmic and rounded. Keys are stable; they are written to drafts.
enum class FadeShape : std::uint8_t { Linear, SCurve, Exponential, Logarithmic, Rounded };
inline constexpr FadeShape FadeShapes[] = {FadeShape::Linear, FadeShape::SCurve, FadeShape::Exponential,
                                           FadeShape::Logarithmic, FadeShape::Rounded};

const char* FadeShapeKey(FadeShape shape);
std::optional<FadeShape> FadeShapeFromKey(std::string_view key);

// Gain of a fade-in at `fraction` (0 = silent edge, 1 = full level). A fade-out
// uses the same curve read from its far edge, so both ends mirror each other.
inline double DraftFadeCurve(FadeShape shape, double fraction)
{
    const double x = std::clamp(fraction, 0.0, 1.0);
    if (x <= 0.0 || x >= 1.0)
        return x;
    switch (shape) {
    case FadeShape::SCurve:
        return (1.0 - std::cos(3.14159265358979323846 * x)) * 0.5;
    case FadeShape::Rounded:
        return std::sqrt(x);
    case FadeShape::Exponential:
    case FadeShape::Logarithmic: {
        const double edge = std::pow(10.0, (shape == FadeShape::Exponential ? -60.0 : 15.311) / 20.0);
        return (std::pow(edge, 1.0 - x) - edge) / (1.0 - edge);
    }
    case FadeShape::Linear:
        break;
    }
    return x;
}

struct DraftSource {
    std::string path;
    std::string name;
    DraftTime duration = 0;
};

struct DraftClip {
    ClipId id = 0;
    std::string path;
    std::string name;
    DraftTime start = 0;
    DraftTime sourceIn = 0;
    DraftTime length = 0;
    DraftTime sourceLength = 0;
    DraftTime fadeIn = 0;
    DraftTime fadeOut = 0;
    double gainDb = 0;
    FadeShape fadeInShape = FadeShape::Linear;
    FadeShape fadeOutShape = FadeShape::Linear;
};

// Tracks are kept in display order. `depth` places a track inside the nearest
// shallower track above it, like REAPER folder tracks: a track is a folder when
// the next track is one level deeper.
struct DraftTrack {
    std::string name;
    std::vector<DraftClip> clips;
    std::uint32_t color = 0;
    bool muted = false;
    bool solo = false;
    std::uint8_t depth = 0;
    bool collapsed = false;
};

struct DraftContent {
    std::string title;
    std::vector<DraftTrack> tracks;
};

DraftTime DraftEnd(const DraftContent& content);

// One past the last track of the branch that starts at `track`.
std::size_t DraftBranchEnd(const DraftContent& content, std::size_t track);
bool DraftIsFolder(const DraftContent& content, std::size_t track);
std::optional<std::size_t> DraftParent(const DraftContent& content, std::size_t track);
// Tracks shown in order; children of a collapsed folder are left out.
std::vector<std::size_t> DraftVisibleTracks(const DraftContent& content);

// What the audition plays. A muted folder silences its branch; with any solo
// on, only soloed tracks and the branches of soloed folders sound. Export
// always keeps every track.
inline std::vector<bool> DraftAudibleTracks(const DraftContent& content)
{
    const auto& tracks = content.tracks;
    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [](const auto& track) { return track.solo; });
    std::vector<bool> audible(tracks.size()), muted(tracks.size()), soloed(tracks.size());
    std::vector<std::size_t> folders;
    for (std::size_t index = 0; index < tracks.size(); ++index) {
        while (!folders.empty() && tracks[folders.back()].depth >= tracks[index].depth)
            folders.pop_back();
        muted[index] = tracks[index].muted || (!folders.empty() && muted[folders.back()]);
        soloed[index] = tracks[index].solo || (!folders.empty() && soloed[folders.back()]);
        audible[index] = !muted[index] && (!anySolo || soloed[index]);
        folders.push_back(index);
    }
    return audible;
}

inline double DraftFadeAt(DraftTime position, DraftTime length, DraftTime fadeIn, DraftTime fadeOut,
                          FadeShape inShape = FadeShape::Linear, FadeShape outShape = FadeShape::Linear)
{
    if (position < 0 || position >= length)
        return 0;
    double gain = 1;
    if (fadeIn > 0 && position < fadeIn)
        gain *= DraftFadeCurve(inShape, double(position) / double(fadeIn));
    const auto remaining = length - position;
    if (fadeOut > 0 && remaining < fadeOut)
        gain *= DraftFadeCurve(outShape, double(remaining) / double(fadeOut));
    return gain;
}
inline double DraftGainAt(const DraftClip& clip, DraftTime position)
{
    return std::pow(10.0, clip.gainDb / 20.0) *
           DraftFadeAt(position, clip.length, clip.fadeIn, clip.fadeOut, clip.fadeInShape, clip.fadeOutShape);
}

// Buckets for one on-screen clip. The workbench keeps this waveform in memory
// only; zooming asks for the next power of two, up to one bucket per pixel.
inline int DraftWaveformBuckets(float clipPixels)
{
    constexpr int kMin = 512;
    constexpr int kMax = 16384;
    if (!(clipPixels > 1.0f))
        return kMin;
    int need = static_cast<int>(std::ceil(clipPixels));
    if (need < kMin)
        need = kMin;
    if (need > kMax)
        need = kMax;
    int buckets = kMin;
    while (buckets < need)
        buckets *= 2;
    return buckets;
}

// The fast whole-file overview is 1024 buckets. A clip needs a temporary
// window when that leaves it coarser than one bucket per two pixels.
inline bool DraftWaveformNeedsDetail(DraftTime sourceLength, DraftTime clipLength, float clipPixels)
{
    if (sourceLength <= 0 || clipLength <= 0 || !(clipPixels > 2.0f))
        return false;
    const double overview = 1024.0 * double(clipLength) / double(sourceLength);
    return overview < double(clipPixels) * 0.5;
}
bool ValidDraft(const DraftContent& content);
std::optional<DraftContent> LoadDraft(const std::filesystem::path& path);
bool SaveDraft(const std::filesystem::path& path, const DraftContent& content);
// The same XML text a draft file holds, without touching the filesystem. A clip
// package embeds it so the arrangement can be opened for editing again.
std::string SerializeDraft(const DraftContent& content);
std::optional<DraftContent> ParseDraft(std::string_view bytes);

class Draft {
public:
    const DraftContent& Content() const { return content_; }
    std::uint64_t Revision() const { return revision_; }
    // Changes that leave the sound alone, such as folding a folder.
    std::uint64_t ViewRevision() const { return viewRevision_; }
    bool Reset(DraftContent content = {});
    const DraftClip* Find(ClipId id) const;
    std::optional<std::size_t> TrackOf(ClipId id) const;
    bool CanPlace(const DraftClip& clip, std::size_t track) const;
    bool CanSplit(ClipId id, DraftTime position) const;
    // Several sources get a track each; with a `group` name they are placed
    // in a new folder of that name.
    bool Add(const std::vector<DraftSource>& sources, DraftTime start,
             std::optional<std::size_t> singleTrack = std::nullopt, std::string group = {});
    bool Move(ClipId id, std::size_t track, DraftTime start);
    bool Replace(ClipId id, const DraftClip& clip);
    bool Paste(DraftClip clip, std::size_t track, DraftTime start);
    bool Split(ClipId id, DraftTime position);
    bool Remove(ClipId id);
    bool AddTrack(std::string name);
    bool AddChildTrack(std::size_t parent, std::string name);
    // Puts a new folder in place of `track` and moves the track's branch into it.
    bool WrapTrack(std::size_t track, std::string name);
    // Moves the branch of `track` to the end of `parent`, or to the top level.
    bool MoveTrackInto(std::size_t track, std::optional<std::size_t> parent);
    // Swaps the branch with the neighbouring branch of the same folder.
    bool MoveTrack(std::size_t track, bool up);
    bool CanMoveTrack(std::size_t track, bool up) const;
    // Removes the track together with its branch.
    bool RemoveTrack(std::size_t track);
    bool SetCollapsed(std::size_t track, bool collapsed);
    bool SetTrackColor(std::size_t track, std::uint32_t color);
    bool ToggleTrackMute(std::size_t track);
    bool ToggleTrackSolo(std::size_t track);
    bool Reorder(std::size_t from, std::size_t to);
    bool Rename(std::size_t track, std::string name);
    bool SetTitle(std::string name);
    bool Relink(const std::string& path, const DraftSource& replacement);
    bool CanUndo() const { return !undo_.empty(); }
    bool Undo();
    bool CanRedo() const { return !redo_.empty(); }
    bool Redo();

private:
    bool Commit(DraftContent content);
    DraftContent content_;
    std::vector<DraftContent> undo_;
    std::vector<DraftContent> redo_;
    std::uint64_t revision_ = 0;
    std::uint64_t viewRevision_ = 0;
    ClipId next_ = 1;
};

} // namespace harken::clippackage
