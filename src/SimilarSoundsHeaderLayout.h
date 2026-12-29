#pragma once

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

namespace aura::ui::similar {

inline constexpr float kPrimaryMinWidth = 96.0f;
inline constexpr float kPrimaryMinHeight = 36.0f;
inline constexpr float kPrimaryHorizontalPadding = 16.0f;

inline bool NeedsCompactHeader(const ImVec2& available, float fontSize, float frameHeight) {
    return available.x < 10.0f * fontSize && available.y < 3.0f * frameHeight;
}

inline std::string WrapLabel(const char* text, float width) {
    const float wrapWidth = std::max(1.0f, std::floor(width));
    if (ImGui::CalcTextSize(text).x <= wrapWidth) return text;
    std::string wrapped;
    const char* end = text + std::strlen(text);
    while (text < end) {
        const char* next = ImGui::GetFont()->CalcWordWrapPosition(
            ImGui::GetFontSize(), text, end, wrapWidth);
        if (next <= text) next = text + 1;
        while (next < end && (*next & 0xc0) == 0x80) ++next;
        if (!wrapped.empty()) wrapped += '\n';
        wrapped.append(text, next);
        while (next < end && (*next == ' ' || *next == '\t')) ++next;
        text = next;
    }
    return wrapped;
}

struct HeaderActionMetrics {
    std::string caption;
    ImVec2 actionSize;
    ImVec2 settingsSize;
    ImVec2 padding;
    bool shortened;
};

inline HeaderActionMetrics MeasureHeaderActions(float available, bool compact,
                                               const char* fullLabel, const char* shortLabel) {
    const auto& style = ImGui::GetStyle();
    const float padY = compact ? 2.0f : style.FramePadding.y;
    const float height = std::max(kPrimaryMinHeight, ImGui::GetFontSize() + 2.0f * padY);
    const float room = compact ? std::max(1.0f, available - height - style.ItemSpacing.x) : available;
    const bool shortened = compact && ImGui::CalcTextSize(fullLabel).x + 2.0f * kPrimaryHorizontalPadding > room;
    const char* caption = shortened ? shortLabel : fullLabel;
    const float padX = compact
        ? std::clamp((room - ImGui::CalcTextSize(caption).x) * 0.5f, 2.0f, kPrimaryHorizontalPadding)
        : std::max(kPrimaryHorizontalPadding, style.FramePadding.x);
    std::string wrapped = WrapLabel(caption, room - 2.0f * padX);
    const ImVec2 text = ImGui::CalcTextSize(wrapped.c_str(), nullptr, true);
    return {std::move(wrapped),
            ImVec2(std::max(std::min(kPrimaryMinWidth, room), text.x + 2.0f * padX),
                   std::max(height, text.y + 2.0f * padY)),
            ImVec2(height, height), ImVec2(padX, padY), shortened};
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
