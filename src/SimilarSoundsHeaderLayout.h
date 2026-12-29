#pragma once

#include "imgui.h"

#include <algorithm>
#include <string>

namespace aura::ui::similar {

inline constexpr float kPrimaryMinWidth = 96.0f;
inline constexpr float kPrimaryMinHeight = 36.0f;
inline constexpr float kPrimaryHorizontalPadding = 16.0f;

inline bool NeedsCompactHeader(const ImVec2& available, float fontSize, float frameHeight) {
    return available.x < 10.0f * fontSize && available.y < 3.0f * frameHeight;
}

template <typename Reference, typename Search, typename More>
void DrawHeader(float available, float referenceMin, float actionWidth, float moreWidth,
                Reference drawReference, Search drawSearch, More drawMore, bool compact = false) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float controlsWidth = actionWidth + spacing + moreWidth;
    if (compact && controlsWidth <= available) {
        drawReference(available);
        drawSearch();
        ImGui::SameLine();
        drawMore();
        return;
    }
    const bool oneRow = referenceMin + spacing + controlsWidth <= available;
    const float referenceWidth = oneRow ? available - controlsWidth - spacing :
        std::max(1.0f, available - moreWidth - spacing);
    drawReference(referenceWidth);

    // On narrow panels keep More beside the reference above the search action.
    ImGui::SameLine();
    if (!oneRow) drawMore();
    drawSearch();
    if (oneRow) {
        ImGui::SameLine();
        drawMore();
    }
}

template <typename Button>
void DrawSettingsDisclosure(bool& expanded, const char* name, const ImVec2& size,
                            Button drawButton) {
    const std::string label = std::string(name) + "###SimilarSearchSettings";
    if (drawButton(label.c_str(), size, expanded)) expanded = !expanded;
}

inline void ResetDisclosureOnClose(bool visible, bool& expanded) {
    if (!visible) expanded = false;
}

inline int ResultColumnCount(bool expanded) {
    return expanded ? 5 : 3;
}

} // namespace aura::ui::similar
