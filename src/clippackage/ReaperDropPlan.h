#pragma once

#include "Draft.h"

#include <cmath>
#include <optional>
#include <vector>

namespace harken::clippackage {

inline constexpr wchar_t ReaperDropClipboardFormat[] = L"HarkenSearch.ReaperClipPackage.v1";
inline constexpr char ReaperDropPasteboardType[] = "com.harken.search.reaper-clip-package";

inline std::optional<double> ReaperDropTime(double first, double last, int x, int width)
{
    if (!std::isfinite(first) || !std::isfinite(last) || last <= first || width <= 0 ||
        x < 0 || x >= width)
        return std::nullopt;
    const double time = first + (last - first) * (static_cast<double>(x) / width);
    return time >= 0 && std::isfinite(time) ? std::optional<double>(time) : std::nullopt;
}

// REAPER item fade shapes (C_FADEINSHAPE / C_FADEOUTSHAPE): 0 linear,
// 1 fast start, 2 fast end, 3 fast start steep, 4 fast end steep,
// 5 slow start/end, 6 slow start/end steep. The same index draws the mirrored
// curve on the fade-out side, as the draft does. Only linear is the same curve;
// the others take the nearest REAPER shape.
inline int ReaperFadeShape(FadeShape shape)
{
    switch (shape) {
    case FadeShape::SCurve: return 5;
    case FadeShape::Exponential: return 4;
    case FadeShape::Logarithmic: return 1;
    case FadeShape::Rounded: return 3;
    case FadeShape::Linear: break;
    }
    return 0;
}

struct ReaperClipPlacement {
    double position;
    double sourceIn;
    double length;
    double fadeIn;
    double fadeOut;
    double gain;
    int fadeInShape;
    int fadeOutShape;
};

inline ReaperClipPlacement ReaperPlacement(const DraftClip& clip, double anchor)
{
    return {anchor + double(clip.start) / DraftSecond,
            double(clip.sourceIn) / DraftSecond,
            double(clip.length) / DraftSecond,
            double(clip.fadeIn) / DraftSecond,
            double(clip.fadeOut) / DraftSecond,
            std::pow(10., clip.gainDb / 20.),
            ReaperFadeShape(clip.fadeInShape),
            ReaperFadeShape(clip.fadeOutShape)};
}

// REAPER marks folders by the change of depth from one track to the next
// (I_FOLDERDEPTH): 1 opens a folder, negative values close folders.
inline std::vector<int> ReaperFolderDepths(const DraftContent& content)
{
    std::vector<int> changes;
    changes.reserve(content.tracks.size());
    for (std::size_t index = 0; index < content.tracks.size(); ++index) {
        const int next = index + 1 < content.tracks.size() ? content.tracks[index + 1].depth : 0;
        changes.push_back(next - int(content.tracks[index].depth));
    }
    return changes;
}

} // namespace harken::clippackage
