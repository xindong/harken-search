// 波形上的声道独听标记和播放栏的声像旋钮。
// 函数体从 main.cpp 原样搬来；入口说明见 TransportWidgets.h。

#include "TransportWidgets.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "ui/TextInk.h"
#include "ui/TransportContrast.h"
#include "ui/TransportVisualAudit.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

// Waveform-integrated channel solo affordance.
// Default state is still lightweight, but it owns a translucent contrast capsule
// and text halo so the lane label stays readable when bright waveform strokes run
// through the same pixels. Hover/active only amplify the existing mark.
bool WaveformChannelSoloCapsule(const char* id_str,
                                       const char* label,
                                       bool isActive,
                                       const ImVec2& center,
                                       const ImVec2& size,
                                       bool revealChrome,
                                       bool enabled,
                                       bool* outHovered) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 min(center.x - size.x * 0.5f, center.y - size.y * 0.5f);
    const ImVec2 max(center.x + size.x * 0.5f, center.y + size.y * 0.5f);
    const ImVec2 mouse = ImGui::GetMousePos();
    const bool hovered = mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y;
    const bool pressed = enabled && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (hovered && enabled) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (outHovered) *outHovered = hovered;

    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    const ImVec4 accent = modules.controls.accent;
    const ImVec4 textBase = ImGui::GetStyle().Colors[ImGuiCol_Text];
    const bool chromeVisible = revealChrome || hovered || isActive || !enabled;

    auto withAlpha = [](ImVec4 c, float a) {
        c.w = a;
        return c;
    };
    auto mix = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };

    const float fillAlpha = !enabled
        ? (hovered ? 0.105f : 0.070f)
        : (isActive ? 0.165f : (hovered ? 0.135f : (revealChrome ? 0.090f : 0.070f)));
    const float borderAlpha = !enabled
        ? (hovered ? 0.20f : 0.10f)
        : (isActive ? 0.46f : (hovered ? 0.36f : (revealChrome ? 0.20f : 0.12f)));
    const float textAlpha = !enabled
        ? (hovered ? 0.62f : 0.50f)
        : (isActive ? 1.0f : (hovered ? 0.96f : 0.82f));

    if (chromeVisible) {
        const ImU32 fill = ImGui::GetColorU32(withAlpha(mix(modules.waveform.background, accent, 0.34f), fillAlpha));
        const ImU32 border = ImGui::GetColorU32(withAlpha(accent, borderAlpha));
        dl->AddRectFilled(min, max, fill, size.y * 0.5f);
        dl->AddRect(min, max, border, size.y * 0.5f, 0, 1.0f);
        const ImU32 innerTop = ImGui::GetColorU32(withAlpha(textBase, isActive ? 0.18f : 0.10f));
        dl->AddLine(ImVec2(min.x + 7.0f, min.y + 3.0f), ImVec2(max.x - 7.0f, min.y + 3.0f), innerTop, 1.0f);
    }

    if (isActive) {
        const ImU32 dotCol = ImGui::GetColorU32(withAlpha(accent, 0.92f));
        dl->AddCircleFilled(ImVec2(min.x + 6.0f, center.y), 3.0f, ImGui::GetColorU32(withAlpha(accent, 0.20f)), 16);
        dl->AddCircleFilled(ImVec2(min.x + 6.0f, center.y), 2.2f, dotCol, 12);
    }

    const ImU32 textCol = ImGui::GetColorU32(withAlpha(mix(textBase, accent, isActive ? 0.20f : 0.08f), textAlpha));
    const ImVec2 textPos = aura::ui::TextInk::CenteredLabelPos(min, max, label);
    const ImU32 textHalo = ImGui::GetColorU32(withAlpha(modules.waveform.background, 0.82f));
    dl->AddText(ImVec2(textPos.x - 1.0f, textPos.y), textHalo, label);
    dl->AddText(ImVec2(textPos.x + 1.0f, textPos.y), textHalo, label);
    dl->AddText(ImVec2(textPos.x, textPos.y - 1.0f), textHalo, label);
    dl->AddText(ImVec2(textPos.x, textPos.y + 1.0f), textHalo, label);
    dl->AddText(textPos, textCol, label);
    return pressed;
}

const char* WaveformSoloLaneLabel(int ch, int totalChannels) {
    if (totalChannels <= 1) return "M";
    if (totalChannels == 2) return ch == 0 ? "L" : "R";
    if (totalChannels == 4) {
        static const char* labels4[] = {"L", "R", "LS", "RS"};
        return ch >= 0 && ch < 4 ? labels4[ch] : "?";
    }
    if (totalChannels == 6) {
        static const char* labels6[] = {"L", "R", "C", "LFE", "LS", "RS"};
        return ch >= 0 && ch < 6 ? labels6[ch] : "?";
    }
    if (totalChannels == 8) {
        static const char* labels8[] = {"L", "R", "C", "LFE", "LS", "RS", "BL", "BR"};
        return ch >= 0 && ch < 8 ? labels8[ch] : "?";
    }
    static thread_local char buf[16];
    snprintf(buf, sizeof(buf), "C%d", ch + 1);
    return buf;
}

int ResolveWaveformSoloSemanticChannels(const AppState& state,
                                               const AudioFileInfo& fileInfo,
                                               int displayChannels,
                                               int channelSolo) {
    int sourceChannels = (int)fileInfo.channels;
    const std::string& loadedPath = fileInfo.filePath;
    if (state.selectedResultIndex >= 0 &&
        state.selectedResultIndex < (int)state.searchResults.size()) {
        const AudioRecord& selectedRecord = state.searchResults[(size_t)state.selectedResultIndex];
        const bool selectedIsLoaded =
            (selectedRecord.id > 0 && selectedRecord.id == state.currentFileId) ||
            (!loadedPath.empty() && selectedRecord.filePath == loadedPath);
        if (selectedIsLoaded && selectedRecord.channels > 0) {
            sourceChannels = (int)selectedRecord.channels;
        }
    }

    if (sourceChannels == 1) return 1;
    if (sourceChannels > 0) {
        return std::clamp(channelSolo != 0 ? std::max(displayChannels, sourceChannels) : sourceChannels, 1, 8);
    }
    return std::clamp(displayChannels, 1, 8);
}

// 独立组件：PAN 旋钮 (半圆弧 + 白点 + 蓝字 + 左右排版)
// 布局：左侧 "PAN" 标签 → 中间半圆弧旋钮 → 右侧数值 (L/R/C)
// 拖拽改值、双击归零、右键归零
bool PanKnob(const char* label, float* v, float v_min, float v_max, const ImVec4& transportSurface,
                    const ImVec2& size_arg, float scale) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const auto px = [scale](float value) { return value * scale; };

    ImGuiID id = window->GetID(label);
    ImVec2 pos = window->DC.CursorPos;
    ImRect bb(pos, ImVec2(pos.x + size_arg.x, pos.y + size_arg.y));

    ImGui::ItemSize(size_arg);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered, held;
    ImGui::ButtonBehavior(bb, id, &hovered, &held);
    bool value_changed = false;

    // 1. 拖拽逻辑 (水平+垂直混合)
    if (held && ImGui::IsMouseDragging(0)) {
        float drag_delta = (ImGui::GetIO().MouseDelta.x - ImGui::GetIO().MouseDelta.y) / scale;
        float range = v_max - v_min;
        *v += drag_delta * (range * 0.005f);
        if (*v < v_min) *v = v_min;
        if (*v > v_max) *v = v_max;
        value_changed = true;
    }
    // 双击归零
    if (hovered && ImGui::IsMouseDoubleClicked(0)) {
        *v = 0.0f;
        value_changed = true;
    }
    // 右键归零 (统一手势)
    if (hovered && ImGui::IsMouseClicked(1)) {
        *v = 0.0f;
        value_changed = true;
    }

    bool is_center = (*v == 0.0f);
    bool is_disabled = (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;

    ImVec4* colors = ImGui::GetStyle().Colors;
    const bool isLightTheme = (colors[ImGuiCol_WindowBg].x + colors[ImGuiCol_WindowBg].y + colors[ImGuiCol_WindowBg].z) > 2.2f;
    // 2. 颜色设置 — disabled 时大幅降低亮度和 alpha
    ImU32 text_col, bg_arc_col, fill_arc_col, tick_col, dot_col;
    if (is_disabled) {
        if (isLightTheme) {
            text_col     = ImGui::GetColorU32(ImVec4(0.62f, 0.57f, 0.59f, 0.55f));
            bg_arc_col   = ImGui::GetColorU32(ImVec4(0.86f, 0.82f, 0.84f, 0.55f));
            fill_arc_col = ImGui::GetColorU32(ImVec4(0.76f, 0.71f, 0.73f, 0.55f));
            tick_col     = ImGui::GetColorU32(ImVec4(0.74f, 0.68f, 0.70f, 0.55f));
            dot_col      = ImGui::GetColorU32(ImVec4(0.68f, 0.63f, 0.65f, 0.55f));
        } else {
            text_col     = ImGui::GetColorU32(ImVec4(0.30f, 0.30f, 0.33f, 0.50f));
            bg_arc_col   = ImGui::GetColorU32(ImVec4(0.12f, 0.12f, 0.13f, 0.50f));
            fill_arc_col = ImGui::GetColorU32(ImVec4(0.35f, 0.35f, 0.37f, 0.50f));
            tick_col     = ImGui::GetColorU32(ImVec4(0.20f, 0.20f, 0.22f, 0.50f));
            dot_col      = ImGui::GetColorU32(ImVec4(0.40f, 0.40f, 0.42f, 0.50f));
        }
    } else {
        if (isLightTheme) {
            text_col = is_center ? ImGui::GetColorU32(ImVec4(0.45f, 0.40f, 0.42f, 1.0f))
                                 : ImGui::GetColorU32(ImVec4(0.46f, 0.30f, 0.36f, 1.0f));
            bg_arc_col   = ImGui::GetColorU32(ImVec4(0.84f, 0.80f, 0.82f, 1.0f));
            fill_arc_col = ImGui::GetColorU32(ImVec4(0.22f, 0.20f, 0.22f, 1.0f));
            tick_col = is_center ? ImGui::GetColorU32(ImVec4(0.64f, 0.59f, 0.62f, 1.0f))
                                 : ImGui::GetColorU32(ImVec4(0.35f, 0.32f, 0.34f, 1.0f));
            dot_col      = ImGui::GetColorU32(ImVec4(0.16f, 0.15f, 0.16f, 1.0f));
        } else {
            text_col = is_center ? ImGui::GetColorU32(ImVec4(0.45f, 0.45f, 0.48f, 1.0f))
                                 : ImGui::GetColorU32(ImVec4(0.38f, 0.65f, 0.98f, 1.0f));
            bg_arc_col   = ImGui::GetColorU32(ImVec4(0.15f, 0.15f, 0.16f, 1.0f));
            fill_arc_col = ImGui::GetColorU32(ImVec4(0.89f, 0.89f, 0.91f, 1.0f));
            tick_col = is_center ? ImGui::GetColorU32(ImVec4(0.32f, 0.32f, 0.36f, 1.0f))
                                 : ImGui::GetColorU32(ImVec4(0.63f, 0.63f, 0.67f, 1.0f));
            dot_col      = ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
    }

    const ImVec4 panSurface = is_disabled ? transportSurface : TransportContrast::Over(
        ImVec4(0, 0, 0, isLightTheme ? 0.04f : 0.12f), transportSurface);
    if (!is_disabled) {
        const auto readable = [&](ImU32 color) {
            return ImGui::GetColorU32(TransportContrast::ForSurface(ImGui::ColorConvertU32ToFloat4(color), panSurface, 3.2));
        };
        bg_arc_col = readable(bg_arc_col);
        dot_col = readable(dot_col);
        fill_arc_col = readable(fill_arc_col);
        tick_col = readable(tick_col);
        text_col = ImGui::GetColorU32(TransportContrast::ForSurface(
            ImGui::ColorConvertU32ToFloat4(text_col), transportSurface, 4.7));
    }
    if (TransportVisualAudit::Collecting()) {
        const ImU32 bg = ImGui::GetColorU32(panSurface);
        TransportVisualAudit::Record("pan.arc", false, bg_arc_col, bg, bb.Min, bb.Max, is_disabled);
        TransportVisualAudit::Record("pan.dot", false, dot_col, bg, bb.Min, bb.Max, is_disabled);
        if (!is_center) TransportVisualAudit::Record("pan.value", true, text_col,
            TransportVisualAudit::surface, bb.Min, bb.Max, is_disabled);
    }
    // 3. 标签已去除（节省空间）
    ImDrawList* dl = window->DrawList;

    // 4. 绘制半圆弧旋钮（左侧居中，右侧留给数值文字）
    ImVec2 arc_center = ImVec2(bb.Min.x + px(20.0f), bb.Min.y + size_arg.y * 0.5f + px(6.0f));
    float radius = px(12.0f);
    float thickness = px(2.5f);

    // 4.0 轻微底盘 (单层淡圆)
    if (!is_disabled) {
        dl->AddCircleFilled(arc_center, radius + px(2.0f),
            ImGui::GetColorU32(isLightTheme ? ImVec4(0.0f, 0.0f, 0.0f, 0.04f) : ImVec4(0.0f, 0.0f, 0.0f, 0.12f)), 24);
    }

    // 角度：180°(左) → 360°(右)，270° 为正上方中心
    float angle_min = IM_PI;
    float angle_max = IM_PI * 2.0f;
    float angle_mid = IM_PI * 1.5f;

    // 4.1 背景圆弧 (完整半圆)
    dl->PathClear();
    dl->PathArcTo(arc_center, radius, angle_min, angle_max, 32);
    dl->PathStroke(bg_arc_col, 0, thickness);

    // 4.2 中心刻度线 (顶部垂直短线)
    ImVec2 tick_p1 = ImVec2(arc_center.x, arc_center.y - radius - px(3.0f));
    ImVec2 tick_p2 = ImVec2(arc_center.x, arc_center.y - radius + px(2.0f));
    dl->AddLine(tick_p1, tick_p2, tick_col, px(1.5f));

    // 4.3 填充圆弧 (从中心向当前值方向延伸, 加粗)
    float percentage = (*v - v_min) / (v_max - v_min);
    float angle_val = angle_min + percentage * (angle_max - angle_min);

    if (!is_center) {
        dl->PathClear();
        if (percentage > 0.5f) {
            dl->PathArcTo(arc_center, radius, angle_mid, angle_val, 16);
        } else {
            dl->PathArcTo(arc_center, radius, angle_val, angle_mid, 16);
        }
        dl->PathStroke(fill_arc_col, 0, thickness);

    }

    // 4.4 当前位置指示点
    ImVec2 dot_pos = ImVec2(arc_center.x + radius * cosf(angle_val), arc_center.y + radius * sinf(angle_val));
    dl->AddCircleFilled(dot_pos, px(3.0f), dot_col, 16);

    // 5. 绘制数值 — 右下角（与 BM 风格一致），居中时不显示
    if (!is_center) {
        char val_buf[16];
        if (*v < 0.0f)
            snprintf(val_buf, sizeof(val_buf), "L%.0f", -(*v));
        else
            snprintf(val_buf, sizeof(val_buf), "R%.0f", *v);
        const float knobFontPx = GetTypeScale(ImGui::GetFontSize()).caption;
        ImVec2 tsFull = ImGui::CalcTextSize(val_buf);
        const float relScale = knobFontPx / ImGui::GetFontSize();
        float tw = tsFull.x * relScale, th = tsFull.y * relScale;
        ImVec2 tPos(bb.Max.x - tw - px(1.0f), bb.Max.y - th);
        dl->AddText(ImGui::GetFont(), knobFontPx, tPos, text_col, val_buf);
    }

    return value_changed;
}
