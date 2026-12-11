#pragma once

#include <algorithm>

namespace harken::platform {

enum class UiFontRole {
    Chrome,
    Body,
    Title,
};

enum class UiFontWeight {
    Regular,
    Semibold,
};

struct UiFontSpec {
    int pixels;
    UiFontWeight weight;
};

[[nodiscard]] constexpr UiFontSpec MakeUiFontSpec(UiFontRole role, int readingPixels = 18) {
    if (role == UiFontRole::Chrome) {
        return {14, UiFontWeight::Regular};
    }

    return {
        std::clamp(readingPixels, 10, 36),
        role == UiFontRole::Title ? UiFontWeight::Semibold : UiFontWeight::Regular,
    };
}

}
