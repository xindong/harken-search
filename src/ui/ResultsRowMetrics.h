#pragma once

#include <algorithm>
#include <cmath>

namespace harken::results {

// Geometry of one results-list row, in workspace pixels.
//
// The list hands `rowHeight` to both ImGui::TableNextRow() as the row minimum
// height and ImGuiListClipper as its fixed item pitch, so every cell must fit in
// `rowContentHeight`: the table adds `cellPaddingY` above and below each cell on
// its own. A cell that is as tall as the full row grows the row past
// `rowHeight`; the clipper keeps assuming `rowHeight` and the drawn rows drift
// away from the scroll position a little more with every row that scrolls in.
struct RowMetrics {
    float targetRowHeight = 0.0f;   // requested pitch before pixel rounding
    float cellPaddingY = 0.0f;      // vertical padding the table adds per cell
    float rowContentHeight = 0.0f;  // usable height inside one cell
    float rowHeight = 0.0f;         // pitch for the clipper and TableNextRow
};

inline RowMetrics ComputeRowMetrics(float configuredRowHeight,
                                   float listFontPixels,
                                   float minimumTextHeight,
                                   float workspaceScale) noexcept {
    const float scale = (std::max)(workspaceScale, 0.0f);
    const float fontPx = (std::max)(listFontPixels, 0.0f);
    const float textHeight = (std::max)((std::max)(minimumTextHeight, fontPx), 0.0f);
    const float target = (std::max)((std::max)(configuredRowHeight, 0.0f) * scale,
                                    textHeight + 4.0f * scale);
    const float idealPadding = (std::max)(0.0f, std::floor((target - fontPx) * 0.5f));
    const float padding = (std::min)(idealPadding, 2.0f * scale);
    // Whole-pixel pitch: a fractional pitch makes the clipped row count and the
    // scrollbar agree only approximately, which reads as a one-pixel shimmer on
    // every scroll step.
    const float rowHeight = std::floor(target);
    return {target, padding, rowHeight - padding * 2.0f, rowHeight};
}

// Measure from the panel origin rather than adding the currently visible body
// to a deficit: at high scales the header itself can already be clipped.
inline float HeightForFirstRow(float headerBottom, float rowHeight, float scrollbarHeight,
                               float shellInset, float frameWidth) noexcept {
    return std::ceil(2.0f * shellInset + headerBottom + rowHeight + scrollbarHeight + frameWidth);
}

inline bool CanFitDockedWaveform(float sharedHeight, float minimumWaveform, float resultsHeight) noexcept {
    return resultsHeight <= 0.0f || sharedHeight >= minimumWaveform + resultsHeight;
}

// Close the blank gaps around the path row only when the first row would
// otherwise be cut.
inline bool NeedsTightSpacing(float resultsRoom, float resultsHeight) noexcept {
    return resultsHeight > 0.0f && resultsRoom < resultsHeight;
}

inline float LimitWaveformForRow(float normalLimit, float minimumWaveform,
                                 float sharedHeight, float resultsHeight) noexcept {
    if (resultsHeight <= 0.0f) return normalLimit;
    return std::clamp(sharedHeight - resultsHeight, minimumWaveform, normalLimit);
}

} // namespace harken::results
