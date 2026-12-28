#pragma once

#include <algorithm>
#include <cmath>

namespace harken::settings {

// Widths are measured in the current ImGui coordinate system. The font already
// includes both display DPI and the user's interface zoom.
struct FieldColumns {
    float controlWidth;
    bool stacked;
};

inline FieldColumns ResolveFieldColumns(float rowWidth, float labelWidth, float actionWidth) {
    const float standard = std::min(270.f, rowWidth * .44f);
    // Leave the same 2 px inset as the input fields. Keep ordinary values aligned.
    if (actionWidth <= standard - 2.f) return {standard, false};
    const float required = std::ceil(actionWidth) + 2.f;
    if (required + 20.f + labelWidth <= rowWidth) return {required, false};
    return {rowWidth, true};
}

struct ActionLine {
    int count;
    float width;
};

// X positions relative to the status panel. Reserve the fixed-size Toggle
// and its current state before allocating space to either translated label.
struct StatusLine {
    float captionWidth;
    float captionX;
    float stateX;
    float toggleX;
    bool libraryBelow;
};

inline StatusLine ResolveStatusLine(float panelWidth, float libraryWidth, float captionWidth, float stateWidth) {
    const float toggleX = panelWidth - 12.f - 36.f;
    const float stateX = toggleX - 10.f - stateWidth;
    const float captionEnd = stateX - 8.f;
    const bool below = 12.f + libraryWidth + 24.f + captionWidth > captionEnd;
    return {captionEnd - 12.f, below ? 12.f : captionEnd - captionWidth, stateX, toggleX, below};
}

// Each caption has already been fitted to a full line. Never put a button
// outside the scrollable column just to keep the three access choices together.
inline ActionLine FitActionLine(const float* widths, int count, float gap, float available) {
    ActionLine line{0, 0.f};
    while (line.count < count) {
        const float next = line.width + (line.count ? gap : 0.f) + widths[line.count];
        if (next > available) break;
        line.width = next;
        ++line.count;
    }
    return line;
}

inline bool CompactSettingsFrame(float height, float header, float footer, float frameHeight) {
    // Preserve room for the page heading and the first controls at high DPI.
    return height - header - footer < 5.f * frameHeight;
}

} // namespace harken::settings
