#pragma once
#include <algorithm>
#include <cmath>

namespace aura::ui {

// Logical points. The original fixed metrics remain the default for Windows.
struct AlbumGridLayout {
    float sortWidth = 220.f;
    float headerHeight = 48.f;
    float infoHeight = 58.f;
    float badgeOffset = 18.f;
    bool stacked = false;
    float buttonPadX = 0.f;
    float buttonPadY = 0.f;
    static constexpr float buttonGap = 4.f;
};

inline AlbumGridLayout FitAlbumGrid(float available, float statsWidth, float sortLabelWidth,
                                    float buttonTextWidth, float line, float smallLine,
                                    float gapX, float gapY, float cellY, float padX, float padY) {
    AlbumGridLayout layout;
    const float buttons = buttonTextWidth + 3.f * AlbumGridLayout::buttonGap;
    const float inlineWidth = gapX + sortLabelWidth + 6.f + buttons + 8.f * padX;
    layout.sortWidth = std::max(layout.sortWidth, std::ceil(inlineWidth));
    layout.stacked = statsWidth + layout.sortWidth > available;
    if (layout.stacked) {
        // Put the four actions on their own row. Keep the measured text intact.
        layout.buttonPadX = std::clamp(std::floor((available - buttons) / 8.f), 0.f, padX);
        layout.buttonPadY = std::min(2.f, padY);
        layout.headerHeight = std::ceil(2.f * cellY + line + gapY + line + 2.f * layout.buttonPadY);
    } else {
        const float contents = std::max(line + gapY + smallLine, line + 2.f * padY);
        layout.headerHeight = std::max(layout.headerHeight, std::ceil(2.f * cellY + contents));
    }
    // Reserve two whole text lines above the metadata badges, even at 200%.
    layout.badgeOffset = std::max(layout.badgeOffset, std::ceil(line * 0.78f) + 2.f * padY);
    layout.infoHeight = std::max(layout.infoHeight, 5.f + 2.f * line + gapY + 1.f + layout.badgeOffset);
    return layout;
}

} // namespace aura::ui
