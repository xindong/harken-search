#include "SettingsBodyScrollHeight.h"
#include "SettingsLayout.h"

#include <cstdio>

static int g_pass = 0;
static int g_fail = 0;

static void expect(bool cond, const char* label) {
    if (cond) {
        std::printf("PASS: %s\n", label);
        ++g_pass;
    } else {
        std::printf("FAIL: %s\n", label);
        ++g_fail;
    }
}

int main() {
    using namespace harken::settings;
    {
        const auto normal = ResolveFieldColumns(600.f, 80.f, 152.f);
        expect(!normal.stacked && normal.controlWidth == 264.f,
               "a short action stays in the standard column");
        const auto grew = ResolveFieldColumns(474.f, 118.f, 278.5f);
        expect(!grew.stacked && grew.controlWidth == 281.f,
               "a longer action can borrow unused label space with a right inset");
        const auto stacked = ResolveFieldColumns(474.f, 250.f, 278.5f);
        expect(stacked.stacked && stacked.controlWidth == 474.f,
               "a long label cannot be overprinted by its action");
        const auto install = ResolveFieldColumns(474.f, 360.f, 489.f);
        expect(install.stacked && install.controlWidth == 474.f,
               "an oversized action gets the whole row for its caption");
    }
    {
        const auto wide = ResolveStatusLine(720.f, 214.f, 238.f, 40.f);
        expect(!wide.libraryBelow && wide.captionX >= 12.f + 214.f + 24.f, "regular status stays on one line");
        const auto narrow = ResolveStatusLine(468.f, 550.f, 618.f, 91.f);
        expect(narrow.libraryBelow && narrow.captionX == 12.f, "long library name moves below the switch");
        expect(narrow.captionWidth > 0.f && narrow.captionX + narrow.captionWidth + 8.f == narrow.stateX,
               "the wrapped caption stops before the on/off state");
        expect(narrow.stateX + 91.f + 10.f == narrow.toggleX && narrow.toggleX + 36.f == 468.f - 12.f,
               "status text and the entire switch fit inside the right inset");
    }
    {
        // Measured at 200% in the 880 x 560 host. Body width 474, right inset 12.
        constexpr float english[] = {193.f, 171.f, 141.f};
        constexpr float japanese[] = {133.f, 241.f, 133.f};
        const auto en = FitActionLine(english, 3, 3.f, 462.f);
        const auto ja = FitActionLine(japanese, 3, 3.f, 462.f);
        expect(en.count == 2 && en.width == 367.f, "English third choice goes to a new line");
        expect(ja.count == 2 && ja.width == 377.f, "Japanese third choice goes to a new line");
        expect(FitActionLine(japanese, 3, 3.f, 513.f).count == 3, "exact fit keeps all three choices together");
        expect(FitActionLine(japanese, 3, 3.f, 512.5f).count == 2, "a half-pixel overflow wraps");
        for (const float* sample : {english, japanese}) {
            for (const float dpi : {1.f, 1.25f}) {
                float widths[3];
                for (int i = 0; i < 3; ++i) widths[i] = (sample[i] - 24.f) * dpi + 24.f;
                int first = 0;
                while (first < 3) {
                    const auto line = FitActionLine(widths + first, 3 - first, 3.f, 462.f);
                    if (line.count < 1 || line.width > 462.f) break;
                    first += line.count;
                }
                expect(first == 3, "all choices remain reachable with combined UI and display scaling");
            }
        }
    }
    {
        expect(!CompactSettingsFrame(680.f, 68.f, 72.f, 34.f), "standard dialog keeps its normal spacing");
        expect(CompactSettingsFrame(480.f, 136.f, 144.f, 52.f), "minimum 200% body reclaims vertical padding");
        expect(CompactSettingsFrame(480.f, 170.f, 180.f, 61.f), "125% system DPI plus 200% zoom needs compact spacing");
    }
    {
        expect(ShouldUpdateSettingsBodyContentHeight(0.0f, 400.0f, false),
               "uninitialized stored height accepts the first measurement");
        expect(ShouldUpdateSettingsBodyContentHeight(-1.0f, 400.0f, true),
               "non-positive stored height accepts measurement even when near bottom");
    }
    {
        expect(ShouldUpdateSettingsBodyContentHeight(400.0f, 480.0f, false),
               "away from bottom, growth of 80px is accepted");
        expect(ShouldUpdateSettingsBodyContentHeight(400.0f, 320.0f, false),
               "away from bottom, shrink of 80px is accepted");
    }
    {
        expect(!ShouldUpdateSettingsBodyContentHeight(400.0f, 401.0f, false),
               "away from bottom, sub-2px jitter is ignored");
        expect(!ShouldUpdateSettingsBodyContentHeight(400.0f, 399.0f, true),
               "near bottom, sub-2px jitter is ignored");
        expect(!ShouldUpdateSettingsBodyContentHeight(400.0f, 401.5f, true),
               "near bottom, 1.5px growth is still jitter and ignored");
    }
    {
        expect(ShouldUpdateSettingsBodyContentHeight(400.0f, 520.0f, true),
               "near bottom, expanding a collapsing header must accept the taller measurement");
        expect(ShouldUpdateSettingsBodyContentHeight(400.0f, 402.0f, true),
               "near bottom, growth of exactly 2px is accepted");
        expect(ShouldUpdateSettingsBodyContentHeight(400.0f, 300.0f, true),
               "near bottom, real shrink of 100px is still accepted");
    }
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
