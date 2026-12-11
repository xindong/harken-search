#pragma once

#include <algorithm>
#include <cstdint>

namespace harken::results {

// Default width of the audition-heat column: the tuned minimum, or the header
// label plus its horizontal padding when the list font is large.
inline constexpr float AuditionHeatColumnWidth(float minimumWidth, float labelWidth) noexcept {
    return (std::max)(minimumWidth, labelWidth + 16.0f);
}

// Dot radius inside one heat cell: never larger than the half-cell or a quarter
// of the list text height, so a narrow column cannot bleed into its neighbours.
inline constexpr float AuditionHeatDotRadius(float cellWidth, float listFontPixels) noexcept {
    return (std::min)((std::max)(listFontPixels, 0.0f) * 0.25f, (std::max)(cellWidth, 0.0f) * 0.5f);
}

// Cell box inside one table row. The table itself adds CellPadding.y above and
// below every cell, so a cell as tall as the full row grows the row past the
// RowMinHeight handed to the list clipper; the fixed-pitch clipper then
// disagrees with the rows it draws and the list shifts by that surplus whenever
// the first visible row changes while scrolling.
inline constexpr float AuditionHeatCellHeight(float rowMinHeight, float rowCellPaddingY) noexcept {
    return (std::max)(0.0f, (std::max)(rowMinHeight, 0.0f) - (std::max)(rowCellPaddingY, 0.0f) * 2.0f);
}

inline constexpr std::uint32_t AuditionHeatRgb(int playCount, bool lightBackground = false) noexcept {
    if (playCount >= 1000) return lightBackground ? 0x9A4E12 : 0xEBA56B;
    if (playCount >= 200) return lightBackground ? 0x6743A9 : 0xAA93E8;
    if (playCount >= 100) return lightBackground ? 0x176D72 : 0x52C2C5;
    if (playCount >= 50) return lightBackground ? 0x245EAE : 0x679AEB;
    if (playCount >= 10) return lightBackground ? 0x536981 : 0x8395AA;
    return 0;
}

} // namespace harken::results
