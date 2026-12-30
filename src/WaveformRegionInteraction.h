#pragma once

// 主波形上的选区编辑：入出点和淡变手柄的命中、拖动和绘制，以及视图缩放的平滑。
// 淡变和吸附的计算在 WaveformRegionEditor.h。只在 UI 线程的 ImGui 帧内调用。

#include "imgui.h"

struct AppState;
struct UILocalState;

// 定义在 main.cpp：正在拖动播放头预览。开始拖动选区边缘或淡变时，这里会把它清掉
extern bool s_waveformScrubPreviewActive;

// Half-width of in/out edge grab (wider than fade handle so boundaries are easier to grab).
static constexpr float kEdgeGrabPxWave = 12.0f;
// When fade line is within this screen distance of in/out line, split overlap by midpoint (edge vs fade).
static constexpr float kFadeEdgeProximityPx = 28.0f;
static constexpr float kWaveformViewSmoothTauSec = 0.048f;

// 精修模式的网格、标尺和左上角提示
void DrawWaveformTrimRefineEditorOverlay(
    ImDrawList* dl,
    ImVec2 wfMin,
    float wfW,
    float wfH,
    float viewStart,
    float windowSizeF,
    float durationSec,
    bool waveformHasRegion,
    float inPt,
    float outPt,
    bool isRoseCedar);

// 鼠标是否落在入出点的抓取范围，以及是否在顶部的拖出区
void WaveformRegionEdgeHitTest(
    float mouseX,
    float mouseY,
    float inPt,
    float outPt,
    float viewStart,
    float windowSizeF,
    ImVec2 waveformPos,
    float waveformWidth,
    float waveformHeight,
    bool waveformHasRegion,
    bool trimRefine,
    bool& nearInEdge,
    bool& nearOutEdge,
    bool& isTop15,
    bool& dawTopZone,
    float* outInPixelX = nullptr,
    float* outOutPixelX = nullptr);

// 淡变手柄只在波形上半区可抓；和边缘挨得太近时再用后两个函数按中点分配
bool hitFadeInHandle(
    float mouseX,
    float mouseY,
    float inPt,
    float outPt,
    float fadeInNorm,
    float fadeOutNorm,
    float viewStart,
    float windowSizeF,
    ImVec2 waveformPos,
    float waveformWidth,
    float waveformHeight,
    bool waveformHasRegion);
bool hitFadeOutHandle(
    float mouseX,
    float mouseY,
    float inPt,
    float outPt,
    float fadeInNorm,
    float fadeOutNorm,
    float viewStart,
    float windowSizeF,
    ImVec2 waveformPos,
    float waveformWidth,
    float waveformHeight,
    bool waveformHasRegion);
bool ResolveFadeInHitVsInEdge(float mouseX, bool rawFadeIn, float inPixelX, float fadeInEndX);
bool ResolveFadeOutHitVsOutEdge(float mouseX, bool rawFadeOut, float outPixelX, float fadeOutStartX);

// 悬停、拖动高亮的渐变值，状态存在当前窗口的 ImGuiStorage 里
float UpdateWaveformBinaryAnim(ImGuiID id, bool targetOn, float riseSpeed = 18.0f, float fallSpeed = 14.0f);
ImGuiID GetWaveformScopedStateId(const char* scope, const char* key);

void BeginWaveformFadeDragSession(
    const UILocalState& ui,
    float mouseDownNorm,
    float viewStart,
    float windowSizeF,
    const char* scope);

void DrawWaveformRegionFadeOverlay(
    ImDrawList* drawList,
    float regionLeftX,
    float regionRightX,
    float y0,
    float y1,
    float fadeInEndX,
    float fadeOutStartX,
    float regionFadeInNorm,
    float regionFadeOutNorm,
    float hoverFadeIn,
    float hoverFadeOut,
    float dragFadeIn,
    float dragFadeOut,
    bool isRoseCedarTheme,
    bool trimRefineActive = false);
void DrawWaveformTrimEdgeHandleMinimal(
    ImDrawList* drawList,
    float px,
    float selectionY0,
    float selectionY1,
    ImU32 col,
    float lineWidth);
void DrawWaveformTrimFadeDotMinimal(
    ImDrawList* drawList,
    float cx,
    float cy,
    ImU32 col,
    float radius);

// 拖动进行中每帧调用，松开鼠标时在里面收尾（入出点会按节拍吸附）
void ProcessWaveformFadeDragInteraction(
    AppState& state,
    float waveformPosX,
    float waveformWidth,
    float viewStart,
    float windowSizeF,
    const char* scope);
void ProcessWaveformEdgeDragInteraction(
    AppState& state,
    float waveformPosX,
    float waveformPosY,
    float waveformWidth,
    float waveformHeight);

// 让显示中的缩放和中心逐帧靠近目标值
void PumpWaveformViewDisplaySmoothing(AppState& state, float deltaSeconds);
