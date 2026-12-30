// 主波形上的选区编辑：入出点和淡变手柄的命中、拖动和绘制，精修模式的刻度层，视图缩放的平滑。
// 函数体从 main.cpp 原样搬来；入口说明见 WaveformRegionInteraction.h。

#include "WaveformRegionInteraction.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Localization.h"
#include "UIRenderer.h"
#include "WaveformRegionEditor.h"
#include "WaveformViewResetStateAdapter.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <string>

// --- Waveform region editor (UI state cleanup; see WaveformRegionEditor.h + region editor spec) ---
// Trim-refine mode only: visual editor layer (grid, ruler, axis). No decoder/DB changes.
static float PickTrimRefineTimeStepSec(float visibleWallClockSec, float panelWidthPx) {
    if (visibleWallClockSec <= 1e-8f || panelWidthPx < 20.0f)
        return 0.001f;
    float target = visibleWallClockSec / std::max(4.0f, panelWidthPx / 72.0f);
    static const float kCand[] = {0.001f, 0.002f, 0.005f, 0.01f, 0.02f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f, 120.0f};
    for (float c : kCand) {
        if (c >= target * 0.55f)
            return c;
    }
    return kCand[sizeof(kCand) / sizeof(kCand[0]) - 1];
}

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
    bool isRoseCedar) {
    if (!dl || wfW < 8.0f || wfH < 28.0f || windowSizeF <= 1e-9f)
        return;
    const float wfMaxX = wfMin.x + wfW;
    const float wfMaxY = wfMin.y + wfH;
    const float dur = std::max(durationSec, 1e-6f);

    const ImU32 gridMinor = isRoseCedar ? IM_COL32(108, 140, 190, 18) : IM_COL32(120, 170, 230, 16);
    const ImU32 gridMajor = isRoseCedar ? IM_COL32(118, 152, 202, 30) : IM_COL32(130, 185, 250, 28);
    const ImU32 axisCol   = isRoseCedar ? IM_COL32(135, 162, 210, 46) : IM_COL32(195, 210, 240, 42);
    const ImU32 rulerBg   = isRoseCedar ? IM_COL32(34, 40, 58, 140)   : IM_COL32(10, 14, 24, 150);
    const ImU32 rulerTick = isRoseCedar ? IM_COL32(205, 215, 232, 196) : IM_COL32(175, 195, 230, 200);
    const ImU32 badgeBg   = isRoseCedar ? IM_COL32(36, 44, 64, 226)   : IM_COL32(14, 22, 38, 230);
    const ImU32 badgeFg   = isRoseCedar ? IM_COL32(240, 246, 255, 255) : IM_COL32(225, 238, 255, 255);
    const ImU32 edgeEmph  = isRoseCedar ? IM_COL32(155, 200, 242, 188) : IM_COL32(110, 220, 255, 210);

    const float midY = wfMin.y + wfH * 0.5f;
    dl->AddLine(ImVec2(wfMin.x, midY), ImVec2(wfMaxX, midY), axisCol, 1.0f);

    const float visSec = windowSizeF * dur;
    const float stepSec = PickTrimRefineTimeStepSec(visSec, wfW);
    const float stepNorm = stepSec / dur;
    if (stepNorm > 0.0f && stepNorm <= windowSizeF + 1e-6f) {
        const float firstMajor = std::ceil((viewStart - 1e-7f) / stepNorm) * stepNorm;
        for (float n = firstMajor; n <= viewStart + windowSizeF + 1e-6f; n += stepNorm) {
            if (n < viewStart - 1e-7f)
                continue;
            float xM = wfMin.x + (n - viewStart) / windowSizeF * wfW;
            if (xM < wfMin.x - 2.0f || xM > wfMaxX + 2.0f)
                continue;
            dl->AddLine(ImVec2(xM, wfMin.y), ImVec2(xM, wfMaxY), gridMajor, 1.0f);
            for (int k = 1; k <= 3; ++k) {
                float mn = n + stepNorm * (float)k * 0.25f;
                if (mn > viewStart + windowSizeF + 1e-7f)
                    break;
                float xm = wfMin.x + (mn - viewStart) / windowSizeF * wfW;
                if (xm < wfMin.x - 1.0f || xm > wfMaxX + 1.0f)
                    continue;
                dl->AddLine(ImVec2(xm, wfMin.y), ImVec2(xm, wfMaxY), gridMinor, 1.0f);
            }
        }
    }

    constexpr float kRulerH = 14.0f;
    const float rulerY0 = wfMaxY - kRulerH;
    dl->AddRectFilled(ImVec2(wfMin.x, rulerY0), ImVec2(wfMaxX, wfMaxY), rulerBg);
    dl->AddLine(ImVec2(wfMin.x, rulerY0), ImVec2(wfMaxX, rulerY0), gridMajor, 1.0f);

    if (stepNorm > 0.0f && stepNorm <= windowSizeF + 1e-6f) {
        const float firstMajor2 = std::ceil((viewStart - 1e-7f) / stepNorm) * stepNorm;
        for (float n = firstMajor2; n <= viewStart + windowSizeF + 1e-6f; n += stepNorm) {
            if (n < viewStart - 1e-7f)
                continue;
            float xM = wfMin.x + (n - viewStart) / windowSizeF * wfW;
            if (xM < wfMin.x - 2.0f || xM > wfMaxX + 2.0f)
                continue;
            dl->AddLine(ImVec2(xM, rulerY0), ImVec2(xM, wfMaxY), rulerTick, 1.0f);
            float tSec = n * dur;
            std::string lab = FormatTime(tSec, true);
            ImVec2 ts = ImGui::CalcTextSize(lab.c_str());
            float tx = xM - ts.x * 0.5f;
            tx = std::clamp(tx, wfMin.x + 2.0f, wfMaxX - ts.x - 2.0f);
            dl->AddText(ImVec2(tx, rulerY0 + 1.0f), rulerTick, lab.c_str());
        }
    }

    const char* badgeTitle = L(Wave_InOutRefine);
    const char* badgeSub = L(Wave_BadgeDragHint);
    ImVec2 sz0 = ImGui::CalcTextSize(badgeTitle);
    ImVec2 sz1 = ImGui::CalcTextSize(badgeSub);
    float bw = std::max(sz0.x, sz1.x) + 14.0f;
    float bh = sz0.y + sz1.y + 12.0f;
    ImVec2 b0(wfMin.x + 6.0f, wfMin.y + 6.0f);
    dl->AddRectFilled(b0, ImVec2(b0.x + bw, b0.y + bh), badgeBg, 3.0f);
    dl->AddRect(b0, ImVec2(b0.x + bw, b0.y + bh), gridMajor, 3.0f, 0, 1.0f);
    dl->AddText(ImVec2(b0.x + 7.0f, b0.y + 4.0f), badgeFg, badgeTitle);
    dl->AddText(ImVec2(b0.x + 7.0f, b0.y + 6.0f + sz0.y), ImGui::GetColorU32(ImVec4(0.92f, 0.9f, 0.93f, 0.85f)), badgeSub);

    if (waveformHasRegion) {
        float rL = std::min(inPt, outPt);
        float rR = std::max(inPt, outPt);
        for (float edge : {rL, rR}) {
            float ex = wfMin.x + (edge - viewStart) / windowSizeF * wfW;
            if (ex < wfMin.x - 1.0f || ex > wfMaxX + 1.0f)
                continue;
            dl->AddLine(ImVec2(ex, wfMin.y), ImVec2(ex, wfMaxY), edgeEmph, 2.25f);
        }
    }
}

// Region fade handles (screen-space grab; priority before in/out edges — see waveform region editor spec)
static constexpr float kFadeHandleGrabPx = 6.0f;

// Hit-test: in/out edges + DAW top zone (fade sanctuary trims DAW at region corners)
static constexpr float kWaveformTopDawFrac = 0.15f;

static constexpr float kEdgeGrabPxWaveTopBand = 18.0f; // top band: corners favor in/out edge over DAW
// Trim refine mode: larger edge targets for fine adjustment.
static constexpr float kEdgeGrabPxWaveRefine = 18.0f;
static constexpr float kEdgeGrabPxWaveTopBandRefine = 24.0f;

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
    float* outInPixelX,
    float* outOutPixelX)
{
    isTop15 = mouseY < (waveformPos.y + waveformHeight * kWaveformTopDawFrac);
    nearInEdge = false;
    nearOutEdge = false;
    if (outInPixelX) *outInPixelX = 0.0f;
    if (outOutPixelX) *outOutPixelX = 0.0f;
    if (!waveformHasRegion || waveformWidth <= 0.0f || windowSizeF <= 1e-8f) {
        dawTopZone = isTop15;
        return;
    }
    float inPixelX = waveformPos.x + ((inPt - viewStart) / windowSizeF) * waveformWidth;
    float outPixelX = waveformPos.x + ((outPt - viewStart) / windowSizeF) * waveformWidth;
    if (outInPixelX) *outInPixelX = inPixelX;
    if (outOutPixelX) *outOutPixelX = outPixelX;
    float edgePx = isTop15 ? kEdgeGrabPxWaveTopBand : kEdgeGrabPxWave;
    if (trimRefine)
        edgePx = isTop15 ? kEdgeGrabPxWaveTopBandRefine : kEdgeGrabPxWaveRefine;
    nearInEdge = (fabsf(mouseX - inPixelX) < edgePx);
    nearOutEdge = (fabsf(mouseX - outPixelX) < edgePx);
    // Top 15% does not "cover" left/right refine strips: DAW only when not in edge corridors.
    dawTopZone = isTop15 && !nearInEdge && !nearOutEdge;
    // Spec: narrow top-15% strip must not steal fade / edge hits at region left/right ends.
    if (dawTopZone && waveformHasRegion && waveformWidth > 0.0f) {
        float rL = std::min(inPixelX, outPixelX);
        float rR = std::max(inPixelX, outPixelX);
        const float sanct = std::max(16.0f, kFadeHandleGrabPx + 6.0f);
        if (mouseX >= rL && mouseX <= rL + sanct)
            dawTopZone = false;
        if (mouseX <= rR && mouseX >= rR - sanct)
            dawTopZone = false;
    }
}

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
    bool waveformHasRegion)
{
    (void)fadeInNorm; (void)fadeOutNorm;
    if (!waveformHasRegion || waveformWidth <= 0.0f || windowSizeF <= 1e-8f)
        return false;
// Fade drag zone: upper half only (lower half = direct IN/OUT drag, handle band = zoom drag).
    if (mouseY >= waveformPos.y + waveformHeight * 0.5f)
        return false;
    if (mouseY < waveformPos.y || mouseY > waveformPos.y + waveformHeight)
        return false;
    float rIn = std::min(inPt, outPt);
    // Hit zone: within kEdgeGrabPxWave of the IN edge line
    float inEdgeX = waveformPos.x + ((rIn - viewStart) / windowSizeF) * waveformWidth;
    return fabsf(mouseX - inEdgeX) <= kEdgeGrabPxWave;
}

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
    bool waveformHasRegion)
{
    (void)fadeInNorm; (void)fadeOutNorm;
    if (!waveformHasRegion || waveformWidth <= 0.0f || windowSizeF <= 1e-8f)
        return false;

    if (mouseY >= waveformPos.y + waveformHeight * 0.5f)
        return false;
    if (mouseY < waveformPos.y || mouseY > waveformPos.y + waveformHeight)
        return false;
    float rOut = std::max(inPt, outPt);
    // Hit zone: within kEdgeGrabPxWave of the OUT edge line
    float outEdgeX = waveformPos.x + ((rOut - viewStart) / windowSizeF) * waveformWidth;
    return fabsf(mouseX - outEdgeX) <= kEdgeGrabPxWave;
}

// When fade handle and in/out edge are closer than kFadeEdgeProximityPx, assign the overlap band by
// midpoint so the edge gets a clear zone (fade still wins when lines are farther apart).
bool ResolveFadeInHitVsInEdge(float mouseX, bool rawFadeIn, float inPixelX, float fadeInEndX)
{
    if (!rawFadeIn)
        return false;
    const float lineDist = fabsf(fadeInEndX - inPixelX);
    if (lineDist >= kFadeEdgeProximityPx)
        return true;
    const float split = 0.5f * (inPixelX + fadeInEndX);
    return mouseX >= split;
}

bool ResolveFadeOutHitVsOutEdge(float mouseX, bool rawFadeOut, float outPixelX, float fadeOutStartX)
{
    if (!rawFadeOut)
        return false;
    const float lineDist = fabsf(outPixelX - fadeOutStartX);
    if (lineDist >= kFadeEdgeProximityPx)
        return true;
    const float split = 0.5f * (fadeOutStartX + outPixelX);
    return mouseX <= split;
}

float UpdateWaveformBinaryAnim(ImGuiID id, bool targetOn, float riseSpeed, float fallSpeed)
{
    ImGuiStorage* storage = ImGui::GetStateStorage();
    if (!storage) {
        return targetOn ? 1.0f : 0.0f;
    }
    float value = storage->GetFloat(id, targetOn ? 1.0f : 0.0f);
    const float dt = std::max(0.0f, ImGui::GetIO().DeltaTime);
    if (dt <= 0.0f) {
        return value;
    }
    const float speed = targetOn ? riseSpeed : fallSpeed;
    const float alpha = 1.0f - std::exp(-dt * speed);
    value += ((targetOn ? 1.0f : 0.0f) - value) * alpha;
    storage->SetFloat(id, value);
    return value;
}

ImGuiID GetWaveformScopedStateId(const char* scope, const char* key)
{
    if (!scope || !scope[0]) {
        return ImGui::GetID(key);
    }
    return ImHashStr(key, 0, ImHashStr(scope));
}

void BeginWaveformFadeDragSession(
    const UILocalState& ui,
    float mouseDownNorm,
    float viewStart,
    float windowSizeF,
    const char* scope)
{
    ImGuiStorage* storage = ImGui::GetStateStorage();
    if (!storage) {
        return;
    }
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.MouseDownNorm"), mouseDownNorm);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartFadeIn"), ui.regionFadeInNorm);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartFadeOut"), ui.regionFadeOutNorm);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartViewStart"), viewStart);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartWindowSize"), windowSizeF);
}

static void EndWaveformFadeDragSession(const char* scope)
{
    ImGuiStorage* storage = ImGui::GetStateStorage();
    if (!storage) {
        return;
    }
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeIn.Drag"), 0.0f);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeOut.Drag"), 0.0f);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDotIn.Drag"), 0.0f);
    storage->SetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDotOut.Drag"), 0.0f);
}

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
    bool trimRefineActive)
{
    float rL = std::min(regionLeftX, regionRightX);
    float rR = std::max(regionLeftX, regionRightX);
    const float emphasisIn = std::max(std::clamp(hoverFadeIn, 0.0f, 1.0f), std::clamp(dragFadeIn, 0.0f, 1.0f));
    const float emphasisOut = std::max(std::clamp(hoverFadeOut, 0.0f, 1.0f), std::clamp(dragFadeOut, 0.0f, 1.0f));
    const float lineIn = 1.35f + (trimRefineActive ? 0.35f : 0.0f) + emphasisIn * 0.85f;
    const float lineOut = 1.35f + (trimRefineActive ? 0.35f : 0.0f) + emphasisOut * 0.85f;
    const int aFillIn = trimRefineActive ? 60 : (int)std::lround(34.0f + emphasisIn * 18.0f);
    const int aFillOut = trimRefineActive ? 60 : (int)std::lround(34.0f + emphasisOut * 18.0f);
    const int aLineIn = trimRefineActive ? 220 : (int)std::lround(150.0f + emphasisIn * 50.0f);
    const int aLineOut = trimRefineActive ? 220 : (int)std::lround(150.0f + emphasisOut * 50.0f);

    // Smooth envelope (visual only): ease-in / ease-out along the fade width; fill uses trapezoid strips
    // so the shaded region boundary follows the curve instead of a rectangle + diagonal line.
    auto smoothStep01 = [](float t) -> float {
        t = std::clamp(t, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    auto lerpU32 = [](ImU32 a, ImU32 b, float t) -> ImU32 {
        ImVec4 ca = ImGui::ColorConvertU32ToFloat4(a);
        ImVec4 cb = ImGui::ColorConvertU32ToFloat4(b);
        ImVec4 o(
            ca.x + (cb.x - ca.x) * t,
            ca.y + (cb.y - ca.y) * t,
            ca.z + (cb.z - ca.z) * t,
            ca.w + (cb.w - ca.w) * t);
        return ImGui::ColorConvertFloat4ToU32(o);
    };

    if (regionFadeInNorm > 1e-6f && fadeInEndX > rL + 0.5f) {
        float x1 = std::min(fadeInEndX, rR);
        ImU32 cStrong = IM_COL32(56, 210, 120, aFillIn);
        ImU32 cWeak = IM_COL32(56, 210, 120, 8);
        ImU32 ln = IM_COL32(56, 210, 120, aLineIn);
        const float wFade = x1 - rL;
        if (wFade > 1e-4f) {
            const int nSeg = std::clamp((int)(wFade / 4.0f), 8, 28);
            ImVec2 curvePts[33];
            int nCurve = 0;
            const int maxPts = (int)(sizeof(curvePts) / sizeof(curvePts[0]));
            for (int i = 0; i <= nSeg && nCurve < maxPts; ++i) {
                float t = (float)i / (float)nSeg;
                float x = rL + t * wFade;
                float s = smoothStep01(t);
                float yCurve = y1 + s * (y0 - y1);
                curvePts[nCurve++] = ImVec2(x, yCurve);
            }
            for (int i = 0; i < nSeg; ++i) {
                float t0 = (float)i / (float)nSeg;
                float t1 = (float)(i + 1) / (float)nSeg;
                float xa = rL + t0 * wFade;
                float xb = rL + t1 * wFade;
                float s0 = smoothStep01(t0);
                float s1 = smoothStep01(t1);
                float ycA = y1 + s0 * (y0 - y1);
                float ycB = y1 + s1 * (y0 - y1);
                float tMid = 0.5f * (t0 + t1);
                ImU32 cStrip = lerpU32(cStrong, cWeak, tMid);
                ImVec2 q[4] = {ImVec2(xa, ycA), ImVec2(xb, ycB), ImVec2(xb, y1), ImVec2(xa, y1)};
                drawList->AddConvexPolyFilled(q, 4, cStrip);
            }
            if (nCurve >= 2)
                drawList->AddPolyline(curvePts, nCurve, ln, ImDrawFlags_None, lineIn);
        }
    }
    if (regionFadeOutNorm > 1e-6f && fadeOutStartX < rR - 0.5f) {
        float x0 = std::max(fadeOutStartX, rL);
        ImU32 cWeak = IM_COL32(56, 210, 120, 8);
        ImU32 cStrong = IM_COL32(56, 210, 120, aFillOut);
        ImU32 ln = IM_COL32(56, 210, 120, aLineOut);
        const float wFade = rR - x0;
        if (wFade > 1e-4f) {
            const int nSeg = std::clamp((int)(wFade / 4.0f), 8, 28);
            ImVec2 curvePts[33];
            int nCurve = 0;
            const int maxPts = (int)(sizeof(curvePts) / sizeof(curvePts[0]));
            for (int i = 0; i <= nSeg && nCurve < maxPts; ++i) {
                float t = (float)i / (float)nSeg;
                float x = x0 + t * wFade;
                float s = smoothStep01(t);
                float yCurve = y0 + s * (y1 - y0);
                curvePts[nCurve++] = ImVec2(x, yCurve);
            }
            for (int i = 0; i < nSeg; ++i) {
                float t0 = (float)i / (float)nSeg;
                float t1 = (float)(i + 1) / (float)nSeg;
                float xa = x0 + t0 * wFade;
                float xb = x0 + t1 * wFade;
                float s0 = smoothStep01(t0);
                float s1 = smoothStep01(t1);
                float ycA = y0 + s0 * (y1 - y0);
                float ycB = y0 + s1 * (y1 - y0);
                float tMid = 0.5f * (t0 + t1);
                ImU32 cStrip = lerpU32(cWeak, cStrong, tMid);
                ImVec2 q[4] = {ImVec2(xa, ycA), ImVec2(xb, ycB), ImVec2(xb, y1), ImVec2(xa, y1)};
                drawList->AddConvexPolyFilled(q, 4, cStrip);
            }
            if (nCurve >= 2)
                drawList->AddPolyline(curvePts, nCurve, ln, ImDrawFlags_None, lineOut);
        }
    }
}

void DrawWaveformTrimEdgeHandleMinimal(
    ImDrawList* drawList,
    float px,
    float selectionY0,
    float selectionY1,
    ImU32 col,
    float lineWidth)
{
    if (!drawList)
        return;

    drawList->AddLine(ImVec2(px, selectionY0), ImVec2(px, selectionY1), col, lineWidth);

    const float midY = 0.5f * (selectionY0 + selectionY1);
    const float bodyW = 10.0f;
    const float bodyH = 12.0f;
    const float round = 4.0f;
    const ImVec2 tMin(px - bodyW * 0.5f, midY - bodyH * 0.5f);
    const ImVec2 tMax(px + bodyW * 0.5f, midY + bodyH * 0.5f);

    ImVec4 bodyV = ImGui::ColorConvertU32ToFloat4(col);
    bodyV.x = std::clamp(bodyV.x * 0.88f + 0.06f, 0.0f, 1.0f);
    bodyV.y = std::clamp(bodyV.y * 0.88f + 0.06f, 0.0f, 1.0f);
    bodyV.z = std::clamp(bodyV.z * 0.82f + 0.04f, 0.0f, 1.0f);
    bodyV.w *= 0.82f;
    const ImU32 bodyCol = ImGui::ColorConvertFloat4ToU32(bodyV);

    drawList->AddRectFilled(tMin, tMax, bodyCol, round);
    drawList->AddRect(tMin, tMax, IM_COL32(10, 12, 16, 150), round, 0, 1.0f);
    drawList->AddLine(ImVec2(px, tMin.y + 3.0f), ImVec2(px, tMax.y - 3.0f),
                      IM_COL32(250, 244, 220, 145), 1.0f);
}

void DrawWaveformTrimFadeDotMinimal(
    ImDrawList* drawList,
    float cx,
    float cy,
    ImU32 col,
    float radius)
{
    if (!drawList)
        return;

    ImVec4 bodyV = ImGui::ColorConvertU32ToFloat4(col);
    bodyV.x = std::clamp(bodyV.x * 0.92f + 0.04f, 0.0f, 1.0f);
    bodyV.y = std::clamp(bodyV.y * 0.92f + 0.04f, 0.0f, 1.0f);
    bodyV.z = std::clamp(bodyV.z * 0.90f + 0.03f, 0.0f, 1.0f);
    bodyV.w *= 0.90f;
    const ImU32 bodyCol = ImGui::ColorConvertFloat4ToU32(bodyV);

    drawList->AddCircleFilled(ImVec2(cx, cy), radius, bodyCol, 16);
    drawList->AddCircle(ImVec2(cx, cy), radius, IM_COL32(10, 12, 16, 150), 16, 1.0f);
    drawList->AddLine(ImVec2(cx - 2.0f, cy), ImVec2(cx + 2.0f, cy),
                      IM_COL32(250, 248, 236, 135), 1.0f);
}

void ProcessWaveformFadeDragInteraction(
    AppState& state,
    float waveformPosX,
    float waveformWidth,
    float viewStart,
    float windowSizeF,
    const char* scope)
{
    if (!state.uiState.isFadeDragging)
        return;
    if (!ImGui::IsMouseDown(0)) {
        EndWaveformFadeDragSession(scope);
        state.uiState.isFadeDragging = false;
        return;
    }

    if (waveformWidth <= 1e-8f)
        return;

    float inPt = state.audioEngine.getInPoint();
    float outPt = state.audioEngine.getOutPoint();
    float rIn = std::min(inPt, outPt);
    float rOut = std::max(inPt, outPt);
    float regionLen = rOut - rIn;
    if (regionLen <= 1e-8f) {
        EndWaveformFadeDragSession(scope);
        state.uiState.isFadeDragging = false;
        return;
    }

    ImGuiStorage* storage = ImGui::GetStateStorage();
    ImVec2 mp = ImGui::GetMousePos();
    float t = (mp.x - waveformPosX) / waveformWidth;
    t = std::clamp(t, 0.0f, 1.0f);
    const float dragViewStart = storage
        ? storage->GetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartViewStart"), viewStart)
        : viewStart;
    const float dragWindowSize = storage
        ? storage->GetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartWindowSize"), windowSizeF)
        : windowSizeF;
    float normPos = dragViewStart + t * dragWindowSize;
    normPos = std::clamp(normPos, 0.0f, 1.0f);
    const float mouseDownNorm = storage
        ? storage->GetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.MouseDownNorm"), normPos)
        : normPos;
    const float startFadeIn = storage
        ? storage->GetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartFadeIn"), state.uiState.regionFadeInNorm)
        : state.uiState.regionFadeInNorm;
    const float startFadeOut = storage
        ? storage->GetFloat(GetWaveformScopedStateId(scope, "WaveformFadeDrag.StartFadeOut"), state.uiState.regionFadeOutNorm)
        : state.uiState.regionFadeOutNorm;
    const HarkenSearchFadeSide editedSide = state.uiState.fadeDragIsFadeIn ? HarkenSearchFadeSide::FadeIn : HarkenSearchFadeSide::FadeOut;
    HarkenSearchRegionFadeNorms fades = ComputeAnchoredFadeDrag(
        mouseDownNorm,
        normPos,
        rIn,
        rOut,
        HarkenSearchRegionFadeNorms{startFadeIn, startFadeOut},
        editedSide);
    state.uiState.regionFadeInNorm = fades.fadeInNorm;
    state.uiState.regionFadeOutNorm = fades.fadeOutNorm;
    // Sync to AudioEngine immediately so playback gain matches the displayed curve.
    state.audioEngine.setRegionFadeNorms(fades.fadeInNorm, fades.fadeOutNorm);
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
}

void ProcessWaveformEdgeDragInteraction(
    AppState& state,
    float waveformPosX,
    float waveformPosY,
    float waveformWidth,
    float waveformHeight)
{
    if (state.uiState.isFadeDragging)
        return;
    if (!state.uiState.isEdgeDragging)
        return;

    if (!ImGui::IsMouseDown(0)) {
        // Snap released edge to beat grid (T2, music mode only)
        const bool isMusicModeEdge = (state.settings.productMode == ProductMode::Music);
        if (isMusicModeEdge && state.beatGridSnapEnabled && state.beatGridVisible &&
            state.beatGridBpm > 40.0f) {
            float beatInterval = 60.0f / state.beatGridBpm;
            float fileDur = state.audioEngine.getFileInfo().durationSeconds;
            if (fileDur > 0.0f && beatInterval > 0.0f) {
                auto snapToBeat = [&](float normPos) -> float {
                    float timeSec = normPos * fileDur;
                    float offset = timeSec - state.beatGridOffset;
                    float snapped = state.beatGridOffset
                                  + std::round(offset / beatInterval) * beatInterval;
                    if (std::abs(snapped - timeSec) < 0.08f) // 80ms threshold
                        return std::clamp(snapped / fileDur, 0.0f, 1.0f);
                    return normPos;
                };
                if (state.uiState.edgeDragIsInPoint) {
                    float snapped = snapToBeat(state.audioEngine.getInPoint());
                    float curOut = state.audioEngine.getOutPoint();
                    if (snapped < curOut - 0.001f) state.audioEngine.setInPoint(snapped);
                } else {
                    float snapped = snapToBeat(state.audioEngine.getOutPoint());
                    float curIn = state.audioEngine.getInPoint();
                    if (snapped > curIn + 0.001f) state.audioEngine.setOutPoint(snapped);
                }
            }
        }
        state.uiState.isEdgeDragging = false;
        state.uiState.edgeDragNoZoom = false;
        state.uiState.waveformTrimAutoZoomLatched = false;
        s_waveformScrubPreviewActive = false;
        // Auto-restore view when drag ends: smoothly zoom back to pre-enter state.
        if (state.uiState.waveformTrimRefineActive) {
            state.waveformZoom = state.uiState.trimRefineZoomBeforeEnter;
            state.waveformViewCenter = state.uiState.trimRefineCenterBeforeEnter;
            state.waveformViewAnimTauSec = 0.12f;
            aura::waveform::ExitTrimRefine(state.uiState);
        }
        return;
    }

    ImVec2 mp = ImGui::GetMousePos();
    float t = (mp.x - waveformPosX) / waveformWidth;
    t = std::clamp(t, 0.0f, 1.0f);
    float edgeZoom = std::clamp(state.waveformDisplayZoom, 1.0f, 20.0f);
    float edgeWinSz = 1.0f / edgeZoom;
    float edgeViewStart = (edgeZoom > 1.0f)
        ? std::clamp((float)state.waveformDisplayViewCenter - edgeWinSz * 0.5f, 0.0f, 1.0f - edgeWinSz)
        : 0.0f;
    float newPos = edgeViewStart + t * edgeWinSz;
    newPos = std::clamp(newPos, 0.0f, 1.0f);

    // Adaptive zoom: target ~4s visible window around grabbed edge.
    // zoom = clamp(file_dur / 4.0, 2.0, 20.0) — consistent precision feel across all file lengths.
    // Skipped for lower-zone direct drag (edgeDragNoZoom) where user expects no viewport change.
    if (!state.uiState.waveformTrimAutoZoomLatched && !state.uiState.edgeDragNoZoom) {
        float fileDur = state.audioEngine.getFileInfo().durationSeconds;
        float zoomTarget = (fileDur > 0.0f) ? std::clamp(fileDur / 4.0f, 2.0f, 20.0f) : 2.0f;
        float edgeCenter = state.uiState.edgeDragIsInPoint
            ? state.audioEngine.getInPoint()
            : state.audioEngine.getOutPoint();

        state.uiState.trimRefineZoomBeforeEnter  = (float)state.waveformDisplayZoom;
        state.uiState.trimRefineCenterBeforeEnter = state.waveformDisplayViewCenter;
        state.waveformZoom                        = zoomTarget;
        // Zoom-around-cursor: center the new view so the grabbed handle stays under
        // the user's mouse during the zoom animation. Centering on edgeCenter caused
        // the handle to visually drift toward screen-center (bug F-004-ext).
        const float targetZoomClamped = std::clamp(zoomTarget, 1.0f, 20.0f);
        const float targetWinSz       = 1.0f / targetZoomClamped;
        const float targetHalfWin     = targetWinSz * 0.5f;
        double anchoredCenter = (double)edgeCenter + (0.5f - t) * (double)targetWinSz;
        anchoredCenter = std::clamp(anchoredCenter, (double)targetHalfWin, 1.0 - (double)targetHalfWin);
        state.waveformViewCenter                  = anchoredCenter;
        state.waveformViewAnimTauSec              = 0.06f;   // fast smooth zoom-in animation
        state.uiState.waveformTrimRefineActive    = true;
        state.uiState.waveformTrimAutoZoomLatched = true;

        if (state.audioEngine.isLoaded()) {
            int desiredPeaks = (int)(waveformWidth * zoomTarget * 3.0f);
            desiredPeaks = std::clamp(desiredPeaks, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS, 80000);
            ScheduleDeferredWaveformDetail(state, state.audioEngine.getLoadedFilePath(), desiredPeaks);
        }

        // Use target values (not animated display values) for initial drag position calc
        // so the IN/OUT marker tracks the mouse correctly even during animation frames.
        edgeZoom     = targetZoomClamped;
        edgeWinSz    = targetWinSz;
        edgeViewStart = (edgeZoom > 1.0f)
            ? std::clamp((float)anchoredCenter - edgeWinSz * 0.5f, 0.0f, 1.0f - edgeWinSz)
            : 0.0f;
        newPos = edgeViewStart + t * edgeWinSz;
        newPos = std::clamp(newPos, 0.0f, 1.0f);
    }

    // Handle band (!edgeDragNoZoom): press-and-hold only triggers auto-zoom;
    // IN/OUT movement begins only after mouse moves past a deadzone (i.e. actual drag).
    if (!state.uiState.edgeDragNoZoom) {
        constexpr float kHandleDragDeadzone = 5.0f;
        float dragDist = fabsf(mp.x - state.uiState.edgeDragMouseDownX);
        if (dragDist < kHandleDragDeadzone) {
            s_waveformScrubPreviewActive = false;
            return;
        }
    }

    // Boundary scroll: pan the view when dragging IN/OUT to the waveform edge.
    // Preserves current zoom (including trim-refine precision zoom).
    // Speed is proportional to visible window size so it feels consistent at any zoom.
    if (state.waveformDisplayZoom > 1.0f) {
        constexpr float kScrollZonePx  = 50.0f;   // activation zone near each edge
        constexpr float kScrollBase    = 0.002f;   // base rate; scaled by edgeWinSz below
        const float leftEdge  = waveformPosX;
        const float rightEdge = waveformPosX + waveformWidth;
        float scrollDelta = 0.0f;
        if (mp.x < leftEdge + kScrollZonePx) {
            float prox = 1.0f - std::clamp((mp.x - leftEdge) / kScrollZonePx, 0.0f, 1.0f);
            scrollDelta = -(kScrollBase * edgeWinSz) * prox;
        } else if (mp.x > rightEdge - kScrollZonePx) {
            float prox = std::clamp((mp.x - (rightEdge - kScrollZonePx)) / kScrollZonePx, 0.0f, 1.0f);
            scrollDelta = (kScrollBase * edgeWinSz) * prox;
        }
        if (scrollDelta != 0.0f) {
            double newCenter = std::clamp(
                state.waveformViewCenter + (double)scrollDelta, 0.0, 1.0);
            state.waveformViewCenter        = newCenter;
            state.waveformDisplayViewCenter = newCenter;  // bypass lerp for immediate response
            edgeZoom      = std::clamp(state.waveformDisplayZoom, 1.0f, 20.0f);
            edgeWinSz     = 1.0f / edgeZoom;
            edgeViewStart = std::clamp(
                (float)newCenter - edgeWinSz * 0.5f, 0.0f, 1.0f - edgeWinSz);
            newPos = edgeViewStart + t * edgeWinSz;
            newPos = std::clamp(newPos, 0.0f, 1.0f);
        }
    }

    if (state.uiState.edgeDragIsInPoint) {
        float curOut = state.audioEngine.getOutPoint();
        if (newPos < curOut - 0.001f)
            state.audioEngine.setInPoint(newPos);
    } else {
        float curIn = state.audioEngine.getInPoint();
        if (newPos > curIn + 0.001f)
            state.audioEngine.setOutPoint(newPos);
    }

    // Audio scrub during edge drag is disabled (no sound while dragging IN/OUT).
    s_waveformScrubPreviewActive = false;

    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
}

// Main waveform: smooth display zoom/center toward target (Ctrl+wheel, trim-refine enter/exit, reset).
// Pan/scrollbar drag snap display to target so hit-test stays 1:1 with user intent.

static constexpr float kWaveformViewSnapEpsilonZoom = 2e-4f;
static constexpr double kWaveformViewSnapEpsilonCenter = 1e-6;

void PumpWaveformViewDisplaySmoothing(AppState& state, float deltaSeconds) {
    const float dt = std::max(0.0f, deltaSeconds);
    if (dt <= 0.0f)
        return;
    const float tau = state.waveformViewAnimTauSec;
    const float alpha = 1.0f - std::exp(-dt / tau);
    const float a = std::min(1.0f, alpha);
    state.waveformDisplayZoom += (state.waveformZoom - state.waveformDisplayZoom) * a;
    state.waveformDisplayViewCenter += (state.waveformViewCenter - state.waveformDisplayViewCenter) * (double)a;
    if (std::fabs(state.waveformZoom - state.waveformDisplayZoom) <= kWaveformViewSnapEpsilonZoom &&
        std::fabs(state.waveformViewCenter - state.waveformDisplayViewCenter) <= kWaveformViewSnapEpsilonCenter) {
        state.waveformDisplayZoom = state.waveformZoom;
        state.waveformDisplayViewCenter = state.waveformViewCenter;
        // Restore default tau once animation settles (trim-refine enter/exit override is done).
        state.waveformViewAnimTauSec = kWaveformViewSmoothTauSec;
    }
}
