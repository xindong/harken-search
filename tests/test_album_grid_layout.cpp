#include "ui/AlbumGridLayout.h"
#include <cstdio>

int main() {
    using namespace aura::ui;
    const auto check = [](bool ok, const char* message) {
        if (!ok) std::fprintf(stderr, "FAIL: %s\n", message);
        return ok;
    };
    bool ok = true;
    const AlbumGridLayout original;
    ok &= check(!original.stacked && original.headerHeight == 48.f && original.sortWidth == 220.f &&
                original.infoHeight == 58.f && original.badgeOffset == 18.f, "unchanged fixed layout");
    // Measurements from 14 pt and 28 pt ImGui frames, in logical points.
    const auto normal = FitAlbumGrid(606, 101, 28, 99, 14, 11, 8, 6, 4, 9, 5);
    ok &= check(!normal.stacked && normal.headerHeight == 48 && normal.sortWidth == 225 &&
                normal.infoHeight - normal.badgeOffset == 40, "100% keeps one row and badge origin");
    for (float scale : {1.f, 1.25f, 1.5f, 1.75f, 2.f}) {
        const float text = 99.f * scale, pad = 9.f * scale, stats = 101.f * scale;
        const float needed = stats + std::ceil(8.f * scale + 28.f * scale + 6 + text + 12 + 8 * pad);
        for (float w : {332.f, 356.f, 480.f, 606.f, needed - 1, needed, needed + 1}) {
            const auto l = FitAlbumGrid(w, stats, 28 * scale, text, 14 * scale, 11 * scale,
                                        8 * scale, 6 * scale, 4 * scale, pad, 5 * scale);
            ok &= check(l.stacked == (w < needed), "switch at exact fit");
            if (l.stacked) {
                ok &= check(text + 12 + 8 * l.buttonPadX <= w && l.buttonPadX >= 0,
                            "four button rectangles fit on their own line");
                ok &= check(l.headerHeight >= 42 * scale + 2 * l.buttonPadY, "room for both lines");
            } else {
                ok &= check(l.sortWidth + stats <= w && l.sortWidth + stats >= needed,
                            "counts and all four actions fit on one line");
                ok &= check(l.headerHeight >= 39 * scale, "room for multiline counts");
            }
            ok &= check(l.infoHeight - l.badgeOffset > 5 + 34 * scale, "artist ends before badges");
            ok &= check(l.badgeOffset >= 10.92f * scale + 10 * scale, "badge fits above next cover");
        }
    }
    return ok ? 0 : 1;
}
