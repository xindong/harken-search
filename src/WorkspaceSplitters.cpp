// 主工作区的分隔条：左右列、波形区和停靠区之间的拖动手柄。
// 函数体从 main.cpp 原样搬来；入口说明见 WorkspaceSplitters.h。

#include "WorkspaceSplitters.h"

#include "Theme.h"
#include "ThemeInspector.h"
#include "TransientScrollbarHost.h"
#include "ui/CoreWorkspaceStyle.h"
#include "ui/UiScale.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

float WorkspacePanelGapPx() {
    return std::round(kWorkspaceModuleGutterPx * aura::ui::dpi::UiScale());
}

ImVec4 ResolveThreeDotSplitterColor(
    const ThemeColorScheme& theme,
    bool hovered,
    bool active)
{
    auto mix = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const bool lightTheme = ThemeColors::isLightChromeTheme(theme);
    ImVec4 color = mix(
        mix(theme.waveformSplitterLine, theme.chromeBorder, 0.28f),
        theme.interfaceText,
        lightTheme ? 0.68f : 0.38f);
    if (active) color = mix(color, theme.controlAccent, 0.18f);
    color.w = active
        ? (lightTheme ? 0.58f : 0.68f)
        : (hovered ? (lightTheme ? 0.78f : 0.88f)
                   : (lightTheme ? 0.68f : 0.85f));
    return color;
}

ImVec4 ResolveWaveformSplitterDragBg(const ThemeColorScheme& theme) {
    auto mix = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    ImVec4 color = mix(theme.waveformSplitterBG, theme.controlAccent, 0.10f);
    color.w = 1.0f;
    return color;
}

bool BeginWorkspaceSplitterOverlay(
    const char* id, ImGuiWindow* workspace, const ImVec2& hitMin, const ImVec2& hitSize) {
    ImGui::SetNextWindowViewport(workspace->Viewport->ID);
    ImGui::SetNextWindowPos(hitMin, ImGuiCond_Always);
    ImGui::SetNextWindowSize(hitSize, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
    const bool visible = BeginTransientScrollbarWindow(id, nullptr, flags);
    ImGui::PopStyleVar(3);
    return visible;
}

void LayerWorkspaceSplitterOverlays(ImGuiWindow* workspace) {
    ImGuiContext& context = *ImGui::GetCurrentContext();
    const std::array overlays{
        ImGui::FindWindowByName("##LeftSplitter"),
        ImGui::FindWindowByName("##RightSplitter"),
        ImGui::FindWindowByName("##WaveformSplitterOverlay"),
        ImGui::FindWindowByName("##LeftDockLeafSplitter"),
        ImGui::FindWindowByName("##RightDockLeafSplitter")};
    for (ImGuiWindow* overlay : overlays) {
        if (!overlay || !overlay->Active) continue;
        ImGuiWindow* occluder = nullptr;
        const int firstAboveWorkspace = ImGui::FindWindowDisplayIndex(workspace->RootWindow) + 1;
        for (int index = firstAboveWorkspace; index < context.Windows.Size; ++index) {
            ImGuiWindow* window = context.Windows[index];
            if (window->Viewport != overlay->Viewport || window->RootWindow != window ||
                (!window->Active && !window->WasActive) || window->Hidden ||
                std::find(overlays.begin(), overlays.end(), window) != overlays.end() ||
                std::strstr(window->Name, "##Docked") ||
                std::strncmp(window->Name, "##DockSplitGrip-", 16) == 0) continue;
            if ((window->Flags & ImGuiWindowFlags_Popup) != 0 ||
                window->OuterRectClipped.Overlaps(overlay->OuterRectClipped)) {
                occluder = window;
                break;
            }
        }
        if (occluder) ImGui::BringWindowToDisplayBehind(overlay, occluder);
        else ImGui::BringWindowToDisplayFront(overlay);
    }
}

// Draw a vertical splitter and handle dragging to resize
// Returns true if the width was changed
// invertDelta: true for right-side panels (drag left = increase width)
bool VerticalSplitter(const char* id, float* panelWidth, float minWidth, float maxWidth,
                      float height, ImVec2 centerTop, bool invertDelta) {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiWindow* workspace = ImGui::GetCurrentWindow();
    const ImVec2 hitMin(centerTop.x - kWorkspaceColumnSplitterHitWidth * 0.5f, centerTop.y);
    if (!BeginWorkspaceSplitterOverlay(id, workspace, hitMin, ImVec2(kWorkspaceColumnSplitterHitWidth, height))) {
        ImGui::End();
        return false;
    }
    ImGui::InvisibleButton("##ResizeHit", ImVec2(kWorkspaceColumnSplitterHitWidth, height));
    if (ThemeInspector::IsCollecting()) {
        const char* annotationKey = nullptr;
        if (id && std::strcmp(id, "##LeftSplitter") == 0) annotationKey = "splitter.left";
        else if (id && std::strcmp(id, "##RightSplitter") == 0) annotationKey = "splitter.right";
        if (annotationKey) {
            ThemeInspector::RegisterLastItem(annotationKey, "Panel splitter", "src/main.cpp:VerticalSplitter");
        }
    }
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();
    const bool draggingResize = active && ImGui::IsMouseDragging(0);

    if (hovered || active) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ThemeColorScheme& splitterTheme = ThemeColors::current();
    const ImVec4 splitterColor = ResolveThreeDotSplitterColor(
        splitterTheme, hovered, draggingResize);

    // Three dots along vertical axis (centered): filter|results and results|info splitters.
    {
        const float midY = centerTop.y + height * 0.5f;
        const float gap = ImClamp(height * 0.018f, 5.0f, 9.0f);
        const float edgePad = gap + 3.0f;
        if (height > edgePad * 2.0f + 1.0f) {
            const float r = draggingResize ? 1.95f : (hovered ? 2.15f : 2.0f);
            const ImU32 dotCol = ImGui::GetColorU32(splitterColor);
            aura::ui::workspace::DrawThreeDotSplitterGrip(
                dl, ImVec2(centerTop.x, midY), ImVec2(0.0f, 1.0f), gap, r, dotCol);
        }
    }
    ImGui::End();

    if (draggingResize) {
        float delta = io.MouseDelta.x;
        if (invertDelta) delta = -delta;  // Invert for right-side panels
        *panelWidth = std::clamp(*panelWidth + delta, minWidth, maxWidth);
        return true;
    }

    return false;
}

// Draw a horizontal splitter and handle dragging to resize
bool HorizontalSplitter(const char* id, float* panelHeight, float minHeight, float maxHeight, float width, bool growWhenDraggingDown) {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiWindow* workspace = ImGui::GetCurrentWindow();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float splitterHeight = kWorkspaceHorizontalSplitterHitHeight;
    if (width <= 0) width = ImGui::GetContentRegionAvail().x;

    const bool waveformSplitter = id && std::strcmp(id, "##WaveformSplitter") == 0;
    if (waveformSplitter && !BeginWorkspaceSplitterOverlay(
            "##WaveformSplitterOverlay", workspace, pos, ImVec2(width, splitterHeight))) {
        ImGui::End();
        return false;
    }
    ImGui::InvisibleButton(id, ImVec2(width, splitterHeight));
    if (ThemeInspector::IsCollecting() && waveformSplitter) {
        ThemeInspector::RegisterLastItem(
            "splitter.waveform", "Waveform splitter", "src/main.cpp:HorizontalSplitter");
    }
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();
    const bool draggingResize = active && ImGui::IsMouseDragging(0);
    const bool minimalistLightSplitter = ThemeColors::isLightChromeTheme(ThemeColors::current());
    const bool sidebarSubpaneSplitter = id && std::strstr(id, "RelatedPathsTreeSplitter") != nullptr;

    if (hovered || active) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto splitterWithAlpha = [](ImVec4 c, float a) {
        c.w = a;
        return c;
    };
    auto splitterMix = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const ThemeColorScheme& splitterTheme = ThemeColors::current();
    const ImVec4 transportSeamBg = splitterWithAlpha(
        splitterMix(splitterTheme.transportBarBG, splitterTheme.waveformBG, 0.38f),
        1.0f);
    const ImVec4 waveformSplitterDragBg = ResolveWaveformSplitterDragBg(splitterTheme);
    const ImVec4 idleSeamBg = transportSeamBg;
    const ImVec4 splitterBg = splitterWithAlpha(
        sidebarSubpaneSplitter
            ? splitterTheme.sidebarSubpaneBG
            : (minimalistLightSplitter
                ? splitterTheme.waveformBG
                : (active
                    ? waveformSplitterDragBg
                    : hovered
                        ? splitterMix(transportSeamBg, splitterTheme.chromeBorder, 0.06f)
                        : idleSeamBg)),
        (minimalistLightSplitter && !sidebarSubpaneSplitter) ? 0.0f : 1.0f);
    const bool drawSidebarSubpaneBand = sidebarSubpaneSplitter && (hovered || active);
    if (!waveformSplitter &&
        ((!sidebarSubpaneSplitter && (!minimalistLightSplitter || hovered || active)) || drawSidebarSubpaneBand)) {
        dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + splitterHeight), ImGui::GetColorU32(splitterBg), 0.0f);
    }
    float cy = pos.y + splitterHeight * 0.5f;

    // Keep the splitter readable as a drag target even at rest.
    {
        const float midX = pos.x + width * 0.5f;
        const float gap = ImClamp(width * 0.018f, 5.0f, 9.0f);
        const float edgePad = gap + 3.0f;
        if (width > edgePad * 2.0f + 1.0f) {
            const float r = draggingResize ? 1.95f : (hovered ? 2.15f : 2.0f);
            const ImVec4 dotRgb = ResolveThreeDotSplitterColor(
                splitterTheme, hovered, draggingResize);
            const ImU32 dotCol = ImGui::GetColorU32(dotRgb);
            aura::ui::workspace::DrawThreeDotSplitterGrip(
                dl, ImVec2(midX, cy), ImVec2(1.0f, 0.0f), gap, r, dotCol);
        }
    }

    if (waveformSplitter) ImGui::End();

    if (draggingResize) {
        float delta = io.MouseDelta.y;
        *panelHeight = std::clamp(
            *panelHeight + (growWhenDraggingDown ? delta : -delta),
            minHeight,
            maxHeight);  // Default: drag up = increase bottom panel height.
        return true;
    }

    return false;
}
