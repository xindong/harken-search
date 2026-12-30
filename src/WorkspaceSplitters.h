#pragma once

// 主工作区的分隔条：左右列、波形区和停靠区之间的拖动手柄。只在 UI 线程的 ImGui 帧内调用。

#include "imgui.h"

struct ImGuiWindow;
struct ThemeColorScheme;

static constexpr float kWorkspaceModuleGutterPx = 8.0f;
static constexpr float kWorkspaceColumnSplitterHitWidth = 12.0f;
static constexpr float kWorkspaceHorizontalSplitterHitHeight = 6.0f;

// 两个面板之间的间隔，按界面缩放取整
float WorkspacePanelGapPx();

// 三点手柄和波形分隔条拖动时的配色
ImVec4 ResolveThreeDotSplitterColor(const ThemeColorScheme& theme, bool hovered, bool active);
ImVec4 ResolveWaveformSplitterDragBg(const ThemeColorScheme& theme);

// 分隔条放在单独的透明窗口里，保证在面板之上也能拖到。
// Begin 之后不管返回什么，调用方都要 ImGui::End()；Layer 在一帧末尾调整它和弹窗的先后
bool BeginWorkspaceSplitterOverlay(
    const char* id, ImGuiWindow* workspace, const ImVec2& hitMin, const ImVec2& hitSize);
void LayerWorkspaceSplitterOverlays(ImGuiWindow* workspace);

// 拖动时改写宽度或高度并返回 true。右侧面板用 invertDelta，向左拖变宽；
// growWhenDraggingDown 为 true 时向下拖变高
bool VerticalSplitter(const char* id, float* panelWidth, float minWidth, float maxWidth,
                      float height, ImVec2 centerTop, bool invertDelta = false);
bool HorizontalSplitter(const char* id, float* panelHeight, float minHeight = 50.0f, float maxHeight = 500.0f, float width = 0.0f, bool growWhenDraggingDown = false);
