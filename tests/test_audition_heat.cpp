#include "ui/AuditionHeat.h"

#include <cstdint>
#include <iostream>
#include <limits>

struct TestCase {
    int count;
    std::uint32_t expectedDarkRgb;
    std::uint32_t expectedLightRgb;
};

int main() {
    constexpr TestCase cases[] = {
        {-1, 0, 0}, {0, 0, 0}, {9, 0, 0},
        {10, 0x8395AA, 0x536981}, {11, 0x8395AA, 0x536981}, {49, 0x8395AA, 0x536981},
        {50, 0x679AEB, 0x245EAE}, {51, 0x679AEB, 0x245EAE}, {99, 0x679AEB, 0x245EAE},
        {100, 0x52C2C5, 0x176D72}, {101, 0x52C2C5, 0x176D72}, {199, 0x52C2C5, 0x176D72},
        {200, 0xAA93E8, 0x6743A9}, {201, 0xAA93E8, 0x6743A9}, {999, 0xAA93E8, 0x6743A9},
        {1000, 0xEBA56B, 0x9A4E12}, {1001, 0xEBA56B, 0x9A4E12},
        {std::numeric_limits<int>::max(), 0xEBA56B, 0x9A4E12},
    };
    for (const auto& test : cases) {
        if (harken::results::AuditionHeatRgb(test.count) != test.expectedDarkRgb) {
            std::cerr << "Unexpected dark-background audition heat color for " << test.count << " plays\n";
            return 1;
        }
        if (harken::results::AuditionHeatRgb(test.count, true) != test.expectedLightRgb) {
            std::cerr << "Unexpected light-background audition heat color for " << test.count << " plays\n";
            return 1;
        }
    }

    // Column width: tuned minimum wins until the header label needs more room.
    if (harken::results::AuditionHeatColumnWidth(72.0f, 20.0f) != 72.0f ||
        harken::results::AuditionHeatColumnWidth(72.0f, 120.0f) != 136.0f) {
        std::cerr << "Audition heat column width did not follow the label\n";
        return 1;
    }

    // Dot radius: a quarter of the list text height, never wider than the cell.
    if (harken::results::AuditionHeatDotRadius(200.0f, 13.0f) != 3.25f ||
        harken::results::AuditionHeatDotRadius(4.0f, 13.0f) != 2.0f ||
        harken::results::AuditionHeatDotRadius(0.0f, 13.0f) != 0.0f ||
        harken::results::AuditionHeatDotRadius(-8.0f, -3.0f) != 0.0f) {
        std::cerr << "Audition heat dot radius left its cell bounds\n";
        return 1;
    }

    std::cout << "Audition heat: 18 threshold cases in each theme, "
                 "2 column widths and 4 dot radii passed\n";
}
