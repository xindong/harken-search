// 主波形视图：波形本体、频谱配色和调色板弹窗、起音点、加载占位。
// 函数体从 main.cpp 原样搬来；入口说明见 MainWaveformView.h。

#include "MainWaveformView.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "DbNorm.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "Theme.h"
#include "ThemeInspector.h"
#include "ThemeModuleColors.h"
#include "TooltipHoverDelay.h"
#include "TransientScrollbarHost.h"
#include "UIRenderer.h"
#include "WaveformRegionEditor.h"
#include "WaveformSpectralAnalysis.h"
#include "WaveformSpectralColor.h"
#include "WindowsMain.h"
#include "ui/TextInk.h"
#include "ui/UiScale.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

bool IsLightWaveThemeActive() {
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    const ImVec4& waveformBg = modules.waveform.background;
    return (waveformBg.x + waveformBg.y + waveformBg.z) >= ((220.0f / 255.0f) * 3.0f);
}

WaveformSpectralColor::Paint CurrentWaveformSpectralPaint(AppState& state,
                                                               const AudioFileInfo& file,
                                                               bool waveformReady)
{
    static WaveformSpectralColor::AnalysisCache cache;
    const bool enabled = state.waveformColorMode == WaveformColorMode::FrequencyColored;
    // Start as soon as the load request names the file, so analysis overlaps decoding and
    // waveform generation instead of running after the waveform is already showable.
    const bool loadPending = state.audioEngine.isLoadFilePending();
    const std::string path = loadPending ? state.audioEngine.requestedLoadPath() : file.filePath;
    const bool analyze = (loadPending || waveformReady) && !path.empty();
    const auto* timeline = cache.Update(analyze ? path : std::string{},
        state.audioEngine.fileLoadGeneration(), state.audioEngine.isMono(),
        state.audioEngine.getChannelSolo());
    const bool hold = enabled && analyze && !timeline && cache.IsPending();
    if (!enabled || !timeline) return {nullptr, nullptr, hold};

    const bool lightSurface = ThemeColors::isLightChromeTheme(ThemeColors::current());
    return {timeline, &cache.Colors(state.waveformPalette, g_waveformColor & ~IM_COL32_A_MASK, lightSurface), false};
}

void SetWaveformSpectralColorMode(AppState& state, bool colored)
{
    const auto mode = colored ? WaveformColorMode::FrequencyColored : WaveformColorMode::Classic;
    if (state.waveformColorMode == mode) return;
    state.waveformColorMode = mode;
    MarkSettingsDirty(state);
}

void DrawWaveformPalettePopup(AppState& state)
{
    using namespace WaveformSpectralColor;
    constexpr const char* popupId = "##WaveformPalette";
    const ImVec2 anchorMin = ImGui::GetItemRectMin();
    const ImVec2 anchorMax = ImGui::GetItemRectMax();
    const ImGuiID anchorId = ImGui::GetItemID();
    const bool focused = ImGui::IsItemFocused() && ImGui::IsWindowFocused();
    const bool touchHold = ImGui::GetIO().MouseSource != ImGuiMouseSource_Mouse &&
        ImGui::IsItemActive() && ImGui::GetIO().MouseDownDuration[ImGuiMouseButton_Left] >= 0.45f &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    if ((ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) ||
        (focused && (ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_None, anchorId) ||
                     ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_F10))) || touchHold) {
        if (touchHold) ImGui::ClearActiveID();
        ImGui::OpenPopup(popupId);
    }
    if (!ImGui::IsPopupOpen(popupId)) return;

    const float scale = aura::ui::dpi::UiScale();
    const ImGuiViewport* viewport = ImGui::GetWindowViewport();
    const float gap = 6.0f * scale;
    const float width = std::min(288.0f * scale, viewport->WorkSize.x - 2.0f * gap);
    if (width < 32.0f) return;
    const float left = std::clamp((anchorMin.x + anchorMax.x - width) * 0.5f,
        viewport->WorkPos.x + gap, viewport->WorkPos.x + viewport->WorkSize.x - width - gap);
    const float roomAbove = anchorMin.y - viewport->WorkPos.y;
    const float roomBelow = viewport->WorkPos.y + viewport->WorkSize.y - anchorMax.y;
    const bool above = roomAbove >= 130.0f * scale || roomAbove >= roomBelow;
    ImGui::SetNextWindowPos({left, above ? anchorMin.y - gap : anchorMax.y + gap},
        ImGuiCond_Always, {0.0f, above ? 1.0f : 0.0f});
    ImGui::SetNextWindowSize({width, 0.0f});
    const auto& scheme = ThemeColors::current();
    const bool light = ThemeColors::isLightChromeTheme(scheme);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemeColors::popupBorder(scheme));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {9.0f * scale, 11.0f * scale});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.0f * scale, 4.0f * scale});
    if (BeginTransientScrollbarPopup(popupId, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        auto& palette = state.waveformPalette;
        const auto prior = palette;
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float textRight = origin.x + ImGui::GetContentRegionAvail().x;
        ImGui::TextUnformatted(L(Waveform_Palette));
        char rangeText[24];
        std::snprintf(rangeText, sizeof(rangeText), "%d%% - %d%%", palette.start, palette.end);
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({textRight - ImGui::CalcTextSize(rangeText).x, origin.y});
        ImGui::TextDisabled("%s", rangeText);

        const ImVec2 row = ImGui::GetCursorScreenPos();
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        const float rowHeight = 40.0f * scale;
        const float inset = 6.0f * scale;
        const float trackLeft = row.x + inset;
        const float trackWidth = std::max(1.0f, rowWidth - 2.0f * inset);
        const auto pos = [&](float percent) { return trackLeft + trackWidth * percent / 100.0f; };
        const float start = pos(static_cast<float>(palette.start));
        const float end = pos(static_cast<float>(palette.end));
        const float grip = std::min(inset, (end - start) * 0.30f);
        const auto dragPart = [&](const char* id, const char* zone, DragPart part, float from, float to) {
            ImGui::SetCursorScreenPos({from, row.y});
            ImGui::InvisibleButton(id, {to - from, rowHeight}, ImGuiButtonFlags_EnableNav);
            ThemeInspector::RegisterLastItem(zone, L(Waveform_Palette), "src/main.cpp");
            const ImGuiID itemId = ImGui::GetItemID();
            ImGuiStorage* storage = ImGui::GetStateStorage();
            const ImGuiID startKey = itemId ^ 0x5899u;
            const ImGuiID endKey = itemId ^ 0x5A23u;
            if (ImGui::IsItemActivated()) {
                storage->SetInt(startKey, palette.start);
                storage->SetInt(endKey, palette.end);
            }
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const int delta = static_cast<int>(std::lround(
                    100.0f * ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).x / trackWidth));
                palette = MovePalette({storage->GetInt(startKey), storage->GetInt(endKey), palette.steps}, part, delta);
            }
            if (ImGui::IsItemFocused() && ImGui::IsWindowFocused() && !ImGui::IsItemActive()) {
                const int step = ImGui::GetIO().KeyShift ? 5 : 1;
                for (ImGuiKey key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow}) {
                    ImGui::SetKeyOwner(key, itemId);
                    if (ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, itemId))
                        palette = MovePalette(palette, part, key == ImGuiKey_LeftArrow ? -step : step);
                }
            }
            if (ImGui::IsItemHovered() || ImGui::IsItemActive())
                ImGui::SetMouseCursor(part == DragPart::Selection ? ImGuiMouseCursor_Hand : ImGuiMouseCursor_ResizeEW);
            aura::ui::DrawFocusRing();
        };
        dragPart("##PaletteStart", "waveform.palette.start", DragPart::Start, start - inset, start + grip);
        dragPart("##PaletteSelection", "waveform.palette.selection", DragPart::Selection, start + grip, end - grip);
        dragPart("##PaletteEnd", "waveform.palette.end", DragPart::End, end - grip, end + inset);

        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float center = row.y + rowHeight * 0.5f;
        const float top = center - 7.0f * scale;
        const float bottom = center + 7.0f * scale;
        const auto colorAt = [&](float value) {
            return PaletteDataColor(value, light) | IM_COL32_A_MASK;
        };
        for (int stop = 0; stop < 5; ++stop) {
            const float startPercent = stop * 20.0f;
            const float endPercent = startPercent + 20.0f;
            const auto cold = colorAt(startPercent);
            const auto warm = colorAt(endPercent);
            draw->AddRectFilledMultiColor({pos(startPercent), top}, {pos(endPercent), bottom}, cold, warm, warm, cold);
        }
        const float from = pos(static_cast<float>(palette.start));
        const float to = pos(static_cast<float>(palette.end));
        const auto dim = ImGui::GetColorU32(ImGuiCol_PopupBg, 0.64f);
        draw->AddRectFilled({trackLeft, top}, {from, bottom}, dim);
        draw->AddRectFilled({to, top}, {pos(100.0f), bottom}, dim);
        for (int step = 0; step < palette.steps; ++step) {
            const float begin = static_cast<float>(step) / palette.steps;
            const float finish = static_cast<float>(step + 1) / palette.steps;
            const float sample = PaletteSamplePosition(palette, (begin + finish) * 0.5f);
            draw->AddRectFilled({from + (to - from) * begin, top}, {from + (to - from) * finish, bottom}, colorAt(sample));
        }
        const ImU32 outline = ImGui::GetColorU32(ImGuiCol_Text);
        draw->AddRect({from, top}, {to, bottom}, outline, 0.0f, 0, scale);
        for (const float handle : {from, to}) {
            draw->AddRectFilled({handle - 2.0f * scale, top - 3.0f * scale},
                {handle + 2.0f * scale, bottom + 3.0f * scale}, outline, 2.0f * scale);
        }

        ImGui::SetCursorScreenPos({row.x, row.y + rowHeight + ImGui::GetStyle().ItemSpacing.y});
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(L(Waveform_PaletteSteps));
        ImGui::SameLine();
        const float resetWidth = ImGui::CalcTextSize(L(Waveform_PaletteReset)).x
            + 2.0f * ImGui::GetStyle().FramePadding.x;
        ImGui::SetNextItemWidth(std::max(45.0f * scale,
            ImGui::GetContentRegionAvail().x - resetWidth - ImGui::GetStyle().ItemSpacing.x));
        char stepText[32];
        const auto stepLabel = [&](int steps) {
            if (steps == 0) return L(Waveform_PaletteSmooth);
            std::snprintf(stepText, sizeof(stepText), L(Waveform_PaletteCountFmt), steps);
            return static_cast<const char*>(stepText);
        };
        if (BeginTransientScrollbarCombo("##PaletteSteps", stepLabel(palette.steps), ImGuiComboFlags_HeightRegular)) {
            const ImGuiWindow* menu = ImGui::GetCurrentWindow();
            ThemeInspector::RegisterZone(menu->Pos,
                {menu->Pos.x + menu->Size.x, menu->Pos.y + menu->Size.y},
                "waveform.palette.stepsMenu", L(Waveform_PaletteSteps), "src/main.cpp");
            for (int steps = 0; steps <= kMaxPaletteSteps; steps += steps == 0 ? 2 : 1) {
                ImGui::PushID(steps);
                if (ImGui::Selectable(stepLabel(steps), steps == palette.steps)) palette.steps = steps;
                if (ThemeInspector::IsCollecting()) {
                    char zone[48];
                    std::snprintf(zone, sizeof(zone), "waveform.palette.steps.%d", steps);
                    ThemeInspector::RegisterLastItem(zone, L(Waveform_PaletteSteps), "src/main.cpp");
                }
                if (steps == palette.steps) ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ThemeInspector::RegisterLastItem("waveform.palette.steps", L(Waveform_PaletteSteps), "src/main.cpp");
        ImGui::SameLine();
        if (ImGui::Button(L(Waveform_PaletteReset))) palette = {};
        ThemeInspector::RegisterLastItem("waveform.palette.reset", L(Waveform_PaletteReset), "src/main.cpp");
        if (!(palette == prior)) MarkSettingsDirty(state);
        if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

struct WaveOnsetCacheEntry {
    int peakCount = 0;
    bool stereo = false;
    std::vector<float> onsetsNorm; // normalized 0..1
};

static std::unordered_map<std::string, WaveOnsetCacheEntry> g_waveOnsetCache;

// Lightweight onset detector: positive flux peaks with minimum gap.
static std::vector<float> BuildOnsetsFromWaveform(const WaveformData& wf) {
    std::vector<float> out;
    if (!wf.isReady || wf.peaks.empty()) return out;

    int wfCh = wf.numChannels;
    if (wfCh < 1) wfCh = wf.isStereo ? 2 : 1;
    const int peaksPerFrame = wfCh;
    int frameCount = (int)wf.peaks.size() / peaksPerFrame;
    if (frameCount < 8) return out;

    std::vector<float> energy(frameCount, 0.0f);
    for (int f = 0; f < frameCount; ++f) {
        if (wfCh > 1) {
            // Average energy across all channels
            float sum = 0.0f;
            for (int ch = 0; ch < wfCh; ch++)
                sum += fabsf(wf.peaks[f * wfCh + ch]);
            energy[f] = sum / (float)wfCh;
        } else {
            energy[f] = fabsf(wf.peaks[f]);
        }
    }

    std::vector<float> flux(frameCount, 0.0f);
    float sumFlux = 0.0f;
    for (int i = 1; i < frameCount; ++i) {
        float d = energy[i] - energy[i - 1];
        if (d > 0.0f) {
            flux[i] = d;
            sumFlux += d;
        }
    }

    float meanFlux = sumFlux / (float)std::max(1, frameCount - 1);
    float threshold = std::max(0.01f, meanFlux * 2.5f);
    int minGap = std::max(2, frameCount / 400); // ~0.25% timeline gap
    int lastPick = -minGap;

    for (int i = 2; i < frameCount - 2; ++i) {
        if (i - lastPick < minGap) continue;
        float v = flux[i];
        if (v < threshold) continue;
        if (v >= flux[i - 1] && v >= flux[i + 1]) {
            out.push_back((float)i / (float)(frameCount - 1));
            lastPick = i;
        }
    }

    // Fallback to evenly spaced anchors to keep Tab-jump always usable.
    if (out.size() < 2) {
        out.clear();
        const int fallbackCount = 12;
        for (int i = 1; i <= fallbackCount; ++i) {
            out.push_back((float)i / (float)(fallbackCount + 1));
        }
    }
    return out;
}

const std::vector<float>& GetOrBuildWaveOnsets(const std::string& filePath, const WaveformData& wf) {
    auto it = g_waveOnsetCache.find(filePath);
    int peakCount = (int)wf.peaks.size();
    bool stereo = wf.isStereo;
    if (it != g_waveOnsetCache.end()) {
        if (it->second.peakCount == peakCount && it->second.stereo == stereo) {
            return it->second.onsetsNorm;
        }
    }

    WaveOnsetCacheEntry entry;
    entry.peakCount = peakCount;
    entry.stereo = stereo;
    entry.onsetsNorm = BuildOnsetsFromWaveform(wf);
    g_waveOnsetCache[filePath] = std::move(entry);
    return g_waveOnsetCache[filePath].onsetsNorm;
}

// 波形加载中占位符：暗色背景 + 从左到右扫过的微光带
// 当波形数据尚未就绪（正在解码/生成）时调用，给用户"正在加载"的视觉暗示。

void DrawWaveformLoadingPlaceholder(ImVec2 pos, float width, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    // Match DrawMainWaveform ruler offset so placeholder → live has no layout shift
    const float rulerH = 16.0f;
    const ImVec2 bgMin = pos;
    const ImVec2 bgMax = ImVec2(pos.x + width, pos.y + height);
    // Shimmer area starts below the ruler region
    const float shimmerTop = pos.y + rulerH;
    const auto mixColor = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const ImVec4 waveBg = modules.waveform.background;
    const ImVec4 waveAccent = modules.waveform.primary;
    const float bgLuma = waveBg.x * 0.299f + waveBg.y * 0.587f + waveBg.z * 0.114f;
    const bool isLightWaveTheme = bgLuma >= 0.70f;
    const ImVec4 placeholderBg = waveBg;
    const ImVec4 placeholderSweep = isLightWaveTheme
        ? mixColor(waveAccent, placeholderBg, 0.84f)
        : mixColor(waveAccent, placeholderBg, 0.68f);
    const ImVec4 placeholderBorder = isLightWaveTheme
        ? mixColor(waveAccent, placeholderBg, 0.90f)
        : mixColor(waveAccent, placeholderBg, 0.78f);

    // Fill full region (ruler + waveform area) with background
    dl->AddRectFilled(bgMin, bgMax, ImGui::GetColorU32(placeholderBg));

    // 从左到右扫过的微光带（shimmer sweep）— only in waveform area below ruler
    // 周期 1.8 秒，光带宽度占 20% 区域
    const float period = 1.8f;
    const float t = std::fmod((float)ImGui::GetTime(), period) / period; // 0 → 1
    const float bandWidth = width * 0.20f;
    // 光带中心位置：从 -bandWidth 扫到 width + bandWidth（确保完整进出）
    const float totalTravel = width + bandWidth * 2.0f;
    const float bandCenter = -bandWidth + t * totalTravel;
    const float bandLeft  = bandCenter - bandWidth * 0.5f;
    const float bandRight = bandCenter + bandWidth * 0.5f;

    // Clamp 到可见区域
    const float visLeft  = std::max(bandLeft,  0.0f);
    const float visRight = std::min(bandRight, width);
    if (visRight > visLeft) {
        // 光带使用渐变：中心最亮（alpha ~22），边缘透明
        const float mid = bandCenter;
        const float halfW = bandWidth * 0.5f;

        // 左半：从边缘（透明）到中心（亮）
        float segL = std::max(visLeft, bandLeft);
        float segR = std::min(mid, visRight);
        if (segR > segL) {
            float aL = (segL - bandLeft) / halfW;  // 0~1
            float aR = (segR - bandLeft) / halfW;
            int alphaL = (int)(aL * 22.0f);
            int alphaR = (int)(aR * 22.0f);
            ImU32 colL = ImGui::GetColorU32(ImVec4(placeholderSweep.x, placeholderSweep.y, placeholderSweep.z, alphaL / 255.0f));
            ImU32 colR = ImGui::GetColorU32(ImVec4(placeholderSweep.x, placeholderSweep.y, placeholderSweep.z, alphaR / 255.0f));
            dl->AddRectFilledMultiColor(
                ImVec2(pos.x + segL, shimmerTop),
                ImVec2(pos.x + segR, bgMax.y),
                colL, colR, colR, colL);
        }
        // 右半：从中心（亮）到边缘（透明）
        segL = std::max(mid, visLeft);
        segR = std::min(visRight, bandRight);
        if (segR > segL) {
            float aL = 1.0f - (segL - mid) / halfW; // 1~0
            float aR = 1.0f - (segR - mid) / halfW;
            int alphaL = (int)(aL * 22.0f);
            int alphaR = (int)(aR * 22.0f);
            ImU32 colL = ImGui::GetColorU32(ImVec4(placeholderSweep.x, placeholderSweep.y, placeholderSweep.z, alphaL / 255.0f));
            ImU32 colR = ImGui::GetColorU32(ImVec4(placeholderSweep.x, placeholderSweep.y, placeholderSweep.z, alphaR / 255.0f));
            dl->AddRectFilledMultiColor(
                ImVec2(pos.x + segL, shimmerTop),
                ImVec2(pos.x + segR, bgMax.y),
                colL, colR, colR, colL);
        }
    }

    // Skeleton parity with live waveform — eliminate placeholder→live jitter.
    // Live (DrawMainWaveform) draws 5 skeleton elements on top of the
    // background: full-frame border, ruler separator at waveTop, 10 vertical
    // grids, zero-axis line at centerY, and time ruler labels. Pre-drawing
    // A-D in the placeholder keeps them static across the transition — only
    // the waveform geometry appears on load. Time labels (E) intentionally
    // skipped: durationSeconds is unknown while loading; fake ticks mislead.
    // All skeleton colors match live theme tokens but at ~40-60% alpha so
    // the placeholder still reads as "loading", not "loaded".

    // B) Ruler separator line — matches live @ main.cpp DrawMainWaveform
    const float waveTop = pos.y + rulerH;
    const ImU32 skelSeparatorCol = isLightWaveTheme
        ? IM_COL32(135, 162, 208, 45)   // live uses alpha=75; 60%
        : IM_COL32(80, 110, 150, 36);   // live uses alpha=60; 60%
    dl->AddLine(ImVec2(pos.x, waveTop), ImVec2(pos.x + width, waveTop), skelSeparatorCol);

    // D) Vertical grid lines — matches live 10-step grid spanning full height
    const int skelGridCount = 10;
    const ImU32 skelGridCol = isLightWaveTheme
        ? IM_COL32(138, 162, 208, 40)   // live uses alpha=88; ~45%
        : IM_COL32(86, 118, 168, 44);   // live uses alpha=96; ~45%
    for (int i = 1; i < skelGridCount; i++) {
        float gx = pos.x + (width * i / (float)skelGridCount);
        dl->AddLine(ImVec2(gx, pos.y), ImVec2(gx, pos.y + height), skelGridCol);
    }

    // C) Zero-axis line (mono view) — matches live zeroAxisCol at centerY
    const float waveHeightLocal = height - rulerH;
    const float centerY = waveTop + waveHeightLocal * 0.5f;
    const ImU32 skelZeroAxisCol = isLightWaveTheme
        ? IM_COL32(108, 122, 158, 36)   // live uses alpha=72; ~50%
        : IM_COL32(78, 106, 140, 42);   // live uses alpha=82; ~50%
    dl->AddLine(ImVec2(pos.x, centerY), ImVec2(pos.x + width, centerY), skelZeroAxisCol);

    // A) Full-frame border — matches live frameBorderCol covering entire
    // container (pos → pos+width, pos+height). Replaces the previous
    // ruler-area-less border which caused the top 16px edge to pop in.
    const ImVec4 skelBorderColor = ThemeColors::waveformFrameBorder(ThemeColors::current());
    dl->AddRect(pos, bgMax, ImGui::GetColorU32(skelBorderColor), 0.0f, 0, 1.0f);

    ImGui::Dummy(ImVec2(width, height));
}

// Draw main waveform with optional frequency coloring
// transparentBg: if true, skip drawing background (for spectrogram overlay)
// waveformAlpha: 0.0-1.0, controls overall waveform opacity (for blending with spectrogram)

// SECTION 12 - Waveform Drawing

// volumeScale: 0.0-1.0+, scales the waveform amplitude based on current volume
// isReversed: if true, flip the waveform horizontally to match reversed audio playback
// waveformStyle: 0=filled (default), 1=line (faster, lower CPU usage)
void DrawMainWaveform(const WaveformData& waveform, float playbackPos, float width, float height,
                             float inPoint, float outPoint,
                             float zoom, double viewCenter,  // Double precision for long, highly zoomed timelines.
                             float durationSeconds,
                             WaveformSpectralColor::Paint spectralPaint, bool transparentBg,
                             float waveformAlpha, float volumeScale, bool isReversed,
                             int waveformStyle, float regionFadeInNorm,
                             float regionFadeOutNorm, float amplitudeFocusBoost) {
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
#if ARIS_PREVIEW_ISOLATION
    if (g_appState) {
        auto& qr=g_appState->qaRegions;const auto p=ImGui::GetCursorScreenPos();
        qr.waveDrawFrame=ImGui::GetFrameCount();qr.waveDrawStyle=waveformStyle;
        qr.waveDrawBounds={p.x,p.y,p.x+width,p.y+height};
    }
#endif
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const uint8_t bgR = (g_waveformBgColor >> 0) & 0xFF;
    const uint8_t bgG = (g_waveformBgColor >> 8) & 0xFF;
    const uint8_t bgB = (g_waveformBgColor >> 16) & 0xFF;
    const bool isLightWaveTheme = (bgR + bgG + bgB) >= (220 * 3);
    // 缓存基础坐标到循环外，后续 lambda 全部使用此 pos，禁止在循环中调用 GetCursorScreenPos
    const ImVec2 pos = ImGui::GetCursorScreenPos();

// 防御性检查：容器尺寸合法性
    if (width < 1.0f || height < 1.0f) {
        ImGui::Dummy(ImVec2(std::max(1.0f, width), std::max(1.0f, height)));
        return;
    }

// 视口裁剪：所有波形绘制严格限制在容器矩形内
    // 使用 ImDrawList::PushClipRect 硬截断任何超出容器的绘制
    const ImVec2 clipMin = pos;
    const ImVec2 clipMax = ImVec2(pos.x + width, pos.y + height);
    drawList->PushClipRect(clipMin, clipMax, true);

    float zoomClamped = std::clamp(zoom, 1.0f, 20.0f);
    bool zoomCleanMode = (zoomClamped >= 2.0f);
    // Keep viewport mapping in double precision through the full calculation.
    double windowSize = 1.0 / (double)zoomClamped;
    double startNorm = 0.0;
    if (zoomClamped > 1.0f) {
        // 使用 double 精度进行视口起始点计算，确保长音频末尾无偏移
        startNorm = std::clamp(viewCenter - windowSize * 0.5, 0.0, 1.0 - windowSize);
    }
    double endNorm = startNorm + windowSize;

    // 坐标映射 lambda：double 输入 -> float 像素输出
    auto mapNormToX = [&](double n) -> float {
        if (windowSize <= 0.0) return pos.x;
        double t = (n - startNorm) / windowSize;
        return (float)(pos.x + t * (double)width);
    };

// 时间标尺独立区域：波形放大不会覆盖时间轴数字
    // 时间标尺保留在顶部 rulerH 像素，波形只在标尺下方绘制
    const float rulerH = 16.0f; // 时间标尺高度（足够容纳一行文字）
    const float waveTop = pos.y + rulerH; // 波形绘制区域顶部
    // 波形的有效绘制高度（减去标尺区域）
    const float waveHeight = height - rulerH;

    const ImVec4 themeWaveBg = modules.waveform.background;
    const ImVec4 themePlayhead = modules.waveform.playhead;
    auto waveMix = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    auto waveWithAlpha = [](ImVec4 c, float a) {
        c.w = a;
        return c;
    };
    const ImU32 themeWaveBgCol = ImGui::GetColorU32(themeWaveBg);
    // Main waveform background: use the theme token directly so editor changes hit the waveform body itself.
    if (!transparentBg) {
        drawList->AddRectFilled(pos, clipMax, themeWaveBgCol);
    }

    const ImU32 zeroAxisCol = isLightWaveTheme ? IM_COL32(108, 122, 158, 72)  // blue-slate axis on light bg
        : IM_COL32(78, 106, 140, 82);
    const ImVec4 waveformFrameBorder = ThemeColors::waveformFrameBorder(ThemeColors::current());
    const ImU32 frameBorderCol = ImGui::GetColorU32(waveformFrameBorder);

    // Grid lines (time markers) — 贯穿整个容器高度
    int gridCount = zoomCleanMode ? 4 : 10;
    ImU32 gridColor = isLightWaveTheme
        ? (zoomCleanMode ? IM_COL32(148, 172, 215, 68) : IM_COL32(138, 162, 208, 88))
        : (zoomCleanMode ? IM_COL32(92, 126, 176, 70) : IM_COL32(86, 118, 168, 96));
    for (int i = 1; i < gridCount; i++) {
        float x = pos.x + (width * i / (float)gridCount);
        drawList->AddLine(ImVec2(x, pos.y), ImVec2(x, pos.y + height), gridColor);
    }

    // Time ruler labels — 画在顶部标尺区域内，波形不会覆盖
    if (durationSeconds > 0.0f) {
        ImU32 textCol = isLightWaveTheme
            ? (zoomCleanMode ? IM_COL32(68, 98, 152, 188) : IM_COL32(62, 92, 148, 206))
            : (zoomCleanMode ? IM_COL32(160, 182, 214, 190) : IM_COL32(176, 196, 226, 214));
        float viewDur = (float)(windowSize * durationSeconds);
        bool showMs = (viewDur <= 10.0f);
        const std::string startLabel = FormatTime((float)(startNorm * durationSeconds), showMs);
        const std::string endLabel = FormatTime((float)(endNorm * durationSeconds), showMs);
        const float widestLabel = std::max(
            ImGui::CalcTextSize(startLabel.c_str()).x,
            ImGui::CalcTextSize(endLabel.c_str()).x);
        const float minLabelSpacing = std::max(54.0f, widestLabel + 16.0f);
        int labelCount = ComputeWaveformTimeLabelCount(width, minLabelSpacing, zoomCleanMode);
        // Region selections must not suppress ruler labels: when an editor is
        // boxing a range, the timecode inside that box is the primary locator.
        // Keep all visible labels; the waveform clip/region overlay stays below
        // the ruler text rather than turning the labels off.
        for (int i = 0; i <= labelCount; i++) {
            float tNorm = (float)(startNorm + (windowSize * (i / (float)labelCount)));
            float tSec = tNorm * durationSeconds;
            float x = pos.x + width * (i / (float)labelCount);
            std::string label = FormatTime(tSec, showMs);
            drawList->AddText(ImVec2(x + 2, pos.y + 2), textCol, label.c_str());
        }
    }

    // 标尺底部分隔线 — 柔和的视觉分隔
    drawList->AddLine(ImVec2(pos.x, waveTop), ImVec2(pos.x + width, waveTop),
                      isLightWaveTheme ? IM_COL32(135, 162, 208, 75) : IM_COL32(80, 110, 150, 60));

// 波形区域：ClipRect 从标尺下方开始，放大的波形被截断在此区域内
    // 先弹出整体 ClipRect，换成波形专用的裁剪区域
    drawList->PopClipRect();
    const ImVec2 waveClipMin = ImVec2(pos.x, waveTop);
    const ImVec2 waveClipMax = clipMax;
    drawList->PushClipRect(waveClipMin, waveClipMax, true);

    float centerY = waveTop + waveHeight / 2;

    if (waveform.isReady && !waveform.peaks.empty() && !spectralPaint.pending) {
        const int numPeaks = (int)waveform.peaks.size();
        int nCh = waveform.numChannels;
        if (nCh < 1) nCh = waveform.isStereo ? 2 : 1; // backward compat
        const int peaksPerFrame = nCh;
        // 防御：空 buffer 或通道数异常导致除零
        int frameCount = (peaksPerFrame > 0) ? (numPeaks / peaksPerFrame) : 0;
        if (frameCount <= 0) {
            // 数据异常：有 peaks 但 frameCount=0（比如 numPeaks < nCh），跳过绘制
            drawList->PopClipRect();
            ImGui::Dummy(ImVec2(width, height));
            return;
        }
        const int drawableFrameCount = waveform.isProgressiveDetail
            ? std::clamp(waveform.completedPeaks, 0, frameCount)
            : frameCount;
        if (drawableFrameCount <= 0) {
            drawList->PopClipRect();
            ImGui::Dummy(ImVec2(width, height));
            return;
        }

        int startFrame = (int)std::floor(startNorm * frameCount);
        int endFrame = (int)std::ceil(endNorm * frameCount);
        // 严格 clamp 到合法帧范围 [0, frameCount)
        startFrame = std::clamp(startFrame, 0, frameCount - 1);
        endFrame = std::clamp(endFrame, startFrame + 1, frameCount);
        int visibleFrames = std::max(1, endFrame - startFrame);
        float pixelsPerFrame = width / (float)visibleFrames;
        // Cap geometry density to avoid ImDrawList 16-bit index overflow when detail data is very dense.
        // Refine mode (style 3) draws per-pixel columns so allow up to 2.5x width for sub-pixel accuracy.
        int maxDrawSamples = (waveformStyle == 3)
            ? std::max(256, (int)(width * 2.5f))
            : std::max(128, (int)(width * 1.5f));
        int sampleStep = std::max(1, (visibleFrames + maxDrawSamples - 1) / maxDrawSamples);

        // X 坐标右边界（所有绘制点的 X 不得超过此值）
        const float xRight = pos.x + width;

        // Waveform colors with alpha support — always derived from g_waveformColor (set per theme)
        int alpha = (int)(waveformAlpha * 255);
        const uint8_t wR = (g_waveformColor >> 0) & 0xFF;
        const uint8_t wG = (g_waveformColor >> 8) & 0xFF;
        const uint8_t wB = (g_waveformColor >> 16) & 0xFF;
        ImU32 classicWaveColor = IM_COL32(wR, wG, wB, alpha);
        ImU32 classicPeakColor = IM_COL32(
            std::min(255, wR + 28), std::min(255, wG + 28), std::min(255, wB + 28), alpha);

        HarkenSearchRegionFadeNorms regionFades{std::clamp(regionFadeInNorm, 0.0f, 1.0f), std::clamp(regionFadeOutNorm, 0.0f, 1.0f)};
        regionFades = ClampRegionFades(regionFades, HarkenSearchFadeSide::FadeIn, 1.0f);
        regionFades = ClampRegionFades(regionFades, HarkenSearchFadeSide::FadeOut, 1.0f);
        const bool regionEnvelopePreviewActive =
            (outPoint > inPoint) && (regionFades.fadeInNorm > 1e-6f || regionFades.fadeOutNorm > 1e-6f);

        // Volume scaling for waveform amplitude. Refine mode gets extra headroom so quiet transients stay readable.
        const float focusBoost = std::clamp(amplitudeFocusBoost, 1.0f, 3.0f);
        float volScale = std::clamp(volumeScale * focusBoost, 0.0f, 14.0f);

        const bool useSpectral = spectralPaint.timeline && spectralPaint.colors && spectralPaint.timeline->channels == nCh;
#if ARIS_PREVIEW_ISOLATION
        if (g_appState && g_appState->waveformColorMode == WaveformColorMode::FrequencyColored && !useSpectral)
            ++g_appState->qaRegions.waveOriginalWhileColorFrames;
        if (g_appState && useSpectral) g_appState->qaRegions.waveColoredDrawFrame = ImGui::GetFrameCount();
#endif
        const double normPerPixel = windowSize / width;
        auto spectralColorAt = [&](float screenX, int channel, ImU32 original) -> ImU32 {
            if (!useSpectral) return original;
            const double time = startNorm + (screenX - pos.x) * normPerPixel;
            const auto code = spectralPaint.timeline->CodeAt(time, channel, nCh, isReversed);
            if (code == 0) return original;
            return (*spectralPaint.colors)[code] | (original & IM_COL32_A_MASK);
        };

        // Smooth waveform drawing using filled polygons for continuous appearance
        auto drawSmoothWaveform = [&](float baseY, float hRange, int channel, bool isRight = false) {
            if (visibleFrames < 2) return;

            // 安全检查：rms 数据可能为空（非 RMS 模式下解码的波形，用户切换后进入此路径）
            bool hasRms = !waveform.rms.empty() && waveform.rms.size() == waveform.peaks.size();

            // Build upper and lower envelope points (reuse thread-local buffers to avoid per-frame churn)
            thread_local std::vector<ImVec2> upperPeak, lowerPeak, upperRms, lowerRms;
            upperPeak.clear();
            lowerPeak.clear();
            upperRms.clear();
            lowerRms.clear();

            int estimatedPoints = std::max(2, (visibleFrames + sampleStep - 1) / sampleStep);
            upperPeak.reserve(estimatedPoints);
            lowerPeak.reserve(estimatedPoints);
            upperRms.reserve(estimatedPoints);
            lowerRms.reserve(estimatedPoints);

            for (int f = 0; f < visibleFrames; f += sampleStep) {
                int srcFrame = startFrame + f;
                if (srcFrame < 0 || srcFrame >= frameCount) break;
                if (srcFrame >= drawableFrameCount) break;
                // Map each bucket by its center so waveform peaks use the
                // same time anchor as centered FFT spectrogram columns.
                double srcNorm = ((double)srcFrame + 0.5) / (double)frameCount;
                double t = (srcNorm - startNorm) / windowSize;
                float x = pos.x + (float)(t * (double)width);
                if (x > xRight) break; // 视口右边界裁剪
                // Reverse frame index when in reverse mode
                int displayFrame = isReversed ? (frameCount - 1 - srcFrame) : srcFrame;
                if (displayFrame < 0 || displayFrame >= frameCount) continue;
                int idx = (nCh > 1) ? (displayFrame * nCh + channel) : displayFrame;
                if (idx < 0 || idx >= numPeaks) continue;

                const float frameNorm = (frameCount > 1)
                    ? std::clamp((float)srcFrame / (float)(frameCount - 1), 0.0f, 1.0f)
                    : 0.0f;
                const float regionGain = regionEnvelopePreviewActive
                    ? ComputeRegionFadeGain(frameNorm, inPoint, outPoint, regionFades.fadeInNorm, regionFades.fadeOutNorm)
                    : 1.0f;

                float peak = waveform.peaks[idx] * regionGain * hRange * 0.85f * volScale;  // Apply volume scale
                if (peak < 1.0f && waveform.peaks[idx] > 0.0001f) peak = 1.0f;

                // RMS：无数据时用 peak*0.7 近似。RMS 模式(style==2) 刻意压低比例 + 强平滑，与「线条」明显区分
                float rmsScale = (waveformStyle == 2) ? 0.48f : 0.70f;  // 0.48 使内层明显窄于峰值，留出「缝隙」
                float rmsRaw = hasRms ? waveform.rms[idx] : (waveform.peaks[idx] * 0.7f);
                if (hasRms && nCh >= 1) {
                    if (waveformStyle == 2) {
                        // 5 点平滑：RMS 呈平滑「响度带」，与锯齿状峰值轮廓一眼可辨
                        int p2 = idx - 2 * nCh, p1 = idx - nCh, n1 = idx + nCh, n2 = idx + 2 * nCh;
                        float sum = rmsRaw; float cnt = 1.0f;
                        if (p1 >= 0) { sum += waveform.rms[p1]; cnt += 1.0f; }
                        if (n1 < numPeaks) { sum += waveform.rms[n1]; cnt += 1.0f; }
                        if (p2 >= 0) { sum += waveform.rms[p2]; cnt += 1.0f; }
                        if (n2 < numPeaks) { sum += waveform.rms[n2]; cnt += 1.0f; }
                        rmsRaw = sum / cnt;
                    } else {
                        int prevIdx = idx - nCh, nextIdx = idx + nCh;
                        if (prevIdx >= 0 && nextIdx < numPeaks) {
                            float a = waveform.rms[prevIdx], b = waveform.rms[idx], c = waveform.rms[nextIdx];
                            rmsRaw = (a + b + c) * (1.0f / 3.0f);
                        } else if (prevIdx >= 0)
                            rmsRaw = (waveform.rms[prevIdx] + rmsRaw) * 0.5f;
                        else if (nextIdx < numPeaks)
                            rmsRaw = (rmsRaw + waveform.rms[nextIdx]) * 0.5f;
                    }
                }
                float rms = rmsRaw * regionGain * hRange * rmsScale * volScale;
                if (rms < 1.0f && rmsRaw > 0.0001f) rms = 1.0f;

                // Y 坐标宽松 clamp：防止极端 volScale 下顶点坐标远离屏幕，减轻 GPU 负担
                // ClipRect 会做最终精确裁剪，这里只防荒谬值
                const float yTop = waveClipMin.y;
                const float yBot = waveClipMax.y;
                upperPeak.push_back(ImVec2(x, std::clamp(baseY - peak * 0.5f, yTop, yBot)));
                lowerPeak.push_back(ImVec2(x, std::clamp(baseY + peak * 0.5f, yTop, yBot)));
                if (waveformStyle == 2) {
                    // Wwise-style silhouette: lane 底部对齐，向上做 dB 刻度填充
                    float ampLin = rmsRaw * regionGain * volScale;
                    float dbNorm = aura::AmplitudeToDbNorm(ampLin, -60.0f);
                    float laneBottomY = std::clamp(baseY + hRange * 0.5f, yTop, yBot);
                    float laneTopY    = std::clamp(baseY - hRange * 0.5f, yTop, yBot);
                    float topY = laneBottomY - dbNorm * (laneBottomY - laneTopY);
                    upperRms.push_back(ImVec2(x, topY));
                    lowerRms.push_back(ImVec2(x, laneBottomY));
                } else {
                    upperRms.push_back(ImVec2(x, std::clamp(baseY - rms * 0.5f, yTop, yBot)));
                    lowerRms.push_back(ImVec2(x, std::clamp(baseY + rms * 0.5f, yTop, yBot)));
                }

            }

            int n = (int)upperPeak.size();
            if (n < 2) return;
            const ImU32 laneColor = isRight
                ? IM_COL32((uint8_t)(wR * 0.82f), (uint8_t)(wG * 0.82f), (uint8_t)(wB * 0.82f), alpha)
                : classicWaveColor;

            // Draw RMS silhouette.
            // Style 2 (Wwise-like): aggregate samples into 1-pixel columns and draw
            // one solid AddRectFilled per column. Per-sample quads at sub-pixel x
            // spacing rasterize into sparse stripes — per-column rects guarantee a
            // continuous filled band.
            if (waveformStyle == 2 && n >= 1) {
                // RMS 实体填充色跟随当前主题实体波形色 (g_waveformColor)，与 style 0/1 语义一致
                const float laneBottomY = std::clamp(baseY + hRange * 0.5f, waveClipMin.y, waveClipMax.y);
                int i = 0;
                while (i < n) {
                    float colX = std::floor(upperRms[i].x);
                    float colMinY = upperRms[i].y;  // smallest Y = tallest bar (Y grows down)
                    int j = i + 1;
                    while (j < n && std::floor(upperRms[j].x) == colX) {
                        if (upperRms[j].y < colMinY) colMinY = upperRms[j].y;
                        ++j;
                    }
                    if (colMinY < laneBottomY - 0.5f) {
                        drawList->AddRectFilled(
                            ImVec2(colX, colMinY),
                            ImVec2(colX + 1.0f, laneBottomY),
                            spectralColorAt(colX + 0.5f, channel, laneColor));
                    }
                    i = j;
                }
            } else if (n >= 2) {
                int quadCount = n - 1;
                drawList->PrimReserve(quadCount * 6, quadCount * 4);
                for (int k = 0; k < quadCount; k++) {
                    const ImU32 c1 = spectralColorAt(upperRms[k].x, channel, laneColor);
                    ImVec2 a = upperRms[k], b = upperRms[k + 1];
                    ImVec2 c = lowerRms[k + 1], d = lowerRms[k];
                    drawList->PrimQuadUV(a, b, c, d, ImVec2(0,0), ImVec2(1,0), ImVec2(1,1), ImVec2(0,1), c1);
                }
            }

            // Draw peak envelope as polylines (Wwise-style RMS mode suppresses peak outline)
            if (n >= 2 && waveformStyle != 2) {
                const ImU32 peakCol = isRight
                    ? IM_COL32((uint8_t)(wR * 0.68f), (uint8_t)(wG * 0.68f), (uint8_t)(wB * 0.68f), alpha)
                    : classicPeakColor;
                ImU32 glowCol = (peakCol & 0x00FFFFFF) | ((std::max)(26, alpha / 3) << 24);
                float glowW = 2.4f;
                float coreW = 1.25f;
                drawList->AddPolyline(upperPeak.data(), n, glowCol, ImDrawFlags_None, glowW);
                drawList->AddPolyline(lowerPeak.data(), n, glowCol, ImDrawFlags_None, glowW);
                drawList->AddPolyline(upperPeak.data(), n, peakCol, ImDrawFlags_None, coreW);
                drawList->AddPolyline(lowerPeak.data(), n, peakCol, ImDrawFlags_None, coreW);
            }
        };

        // Simple line waveform - GPU-optimized with AddPolyline (single draw call)
        auto drawLineWaveform = [&](float baseY, float hRange, int channel, bool isRight = false) {
            if (visibleFrames < 2) return;

            ImU32 lineCol = isRight
                ? IM_COL32((uint8_t)(wR * 0.82f), (uint8_t)(wG * 0.82f), (uint8_t)(wB * 0.82f), alpha)
                : IM_COL32(wR, wG, wB, alpha);

            // Build upper and lower envelope point arrays first (reuse thread-local buffers)
            thread_local std::vector<ImVec2> upperPoints;
            thread_local std::vector<ImVec2> lowerPoints;
            upperPoints.clear();
            lowerPoints.clear();
            int estimatedPoints = std::max(2, (visibleFrames + sampleStep - 1) / sampleStep);
            upperPoints.reserve(estimatedPoints);
            lowerPoints.reserve(estimatedPoints);

            for (int f = 0; f < visibleFrames; f += sampleStep) {
                int srcFrame = startFrame + f;
                if (srcFrame < 0 || srcFrame >= frameCount) break;
                if (srcFrame >= drawableFrameCount) break;
                double srcNorm = ((double)srcFrame + 0.5) / (double)frameCount;
                double t = (srcNorm - startNorm) / windowSize;
                float x = pos.x + (float)(t * (double)width);
                if (x > xRight) break; // 视口右边界裁剪

                int displayFrame = isReversed ? (frameCount - 1 - srcFrame) : srcFrame;
                if (displayFrame < 0 || displayFrame >= frameCount) continue;
                int idx = (nCh > 1) ? (displayFrame * nCh + channel) : displayFrame;
                if (idx < 0 || idx >= numPeaks) continue;

                float peak = waveform.peaks[idx] * hRange * 0.85f * volScale;
                if (peak < 1.0f && waveform.peaks[idx] > 0.0001f) peak = 1.0f;

                // Y 坐标宽松 clamp：ClipRect 做最终裁剪，这里防荒谬值
                upperPoints.push_back(ImVec2(x, std::clamp(baseY - peak * 0.5f, waveClipMin.y, waveClipMax.y)));
                lowerPoints.push_back(ImVec2(x, std::clamp(baseY + peak * 0.5f, waveClipMin.y, waveClipMax.y)));
            }

            // Submit as two polylines (2 draw calls instead of N*2 AddLine calls)
            if (upperPoints.size() >= 2) {
                const int firstVertex = drawList->VtxBuffer.Size;
                drawList->AddPolyline(upperPoints.data(), (int)upperPoints.size(), lineCol, ImDrawFlags_None, 1.0f);
                drawList->AddPolyline(lowerPoints.data(), (int)lowerPoints.size(), lineCol, ImDrawFlags_None, 1.0f);
                if (useSpectral) {
                    for (int index = firstVertex; index < drawList->VtxBuffer.Size; ++index) {
                        auto& vertex = drawList->VtxBuffer[index];
                        vertex.col = spectralColorAt(vertex.pos.x, channel, vertex.col);
                    }
                }
            }
        };

        // Block waveform - GPU-optimized with PrimReserve batch submission
        auto drawBlockWaveform = [&](float baseY, float hRange, int channel, bool isRight = false) {
            if (visibleFrames < 1) return;

            ImU32 blockCol = isRight
                ? IM_COL32((uint8_t)(wR * 0.82f), (uint8_t)(wG * 0.82f), (uint8_t)(wB * 0.82f), alpha)
                : IM_COL32(wR, wG, wB, alpha);

            float barWidth = std::max(1.0f, pixelsPerFrame * (float)sampleStep - 1.0f);

            // 收集合法的帧索引（同时做边界检查），避免绘制循环中重复计算
            struct BarInfo { float x; int idx; };
            thread_local std::vector<BarInfo> bars;
            bars.clear();
            bars.reserve(std::max(1, (visibleFrames + sampleStep - 1) / sampleStep));

            for (int f = 0; f < visibleFrames; f += sampleStep) {
                int srcFrame = startFrame + f;
                if (srcFrame < 0 || srcFrame >= frameCount) break;
                if (srcFrame >= drawableFrameCount) break;
                double srcNorm = ((double)srcFrame + 0.5) / (double)frameCount;
                double t = (srcNorm - startNorm) / windowSize;
                float x = pos.x + (float)(t * (double)width);
                if (x > xRight) break; // 视口右边界裁剪
                int displayFrame = isReversed ? (frameCount - 1 - srcFrame) : srcFrame;
                if (displayFrame < 0 || displayFrame >= frameCount) continue;
                int idx = (nCh > 1) ? (displayFrame * nCh + channel) : displayFrame;
                if (idx < 0 || idx >= numPeaks) continue;
                bars.push_back({x, idx});
            }
            if (bars.empty()) return;

            // 预过滤：剔除 Y 完全超出容器的矩形（极端振幅情况）
            // 避免 PrimReserve 与实际提交不匹配
            int actualBarCount = 0;
            for (int i = 0; i < (int)bars.size(); i++) {
                float peak = waveform.peaks[bars[i].idx] * hRange * 0.85f * volScale;
                if (peak < 1.0f && waveform.peaks[bars[i].idx] > 0.0001f) peak = 1.0f;
                float halfPeak = peak * 0.5f;
                float yMin = std::clamp(baseY - halfPeak, waveClipMin.y, waveClipMax.y);
                float yMax = std::clamp(baseY + halfPeak, waveClipMin.y, waveClipMax.y);
                if (yMin < yMax) actualBarCount++;
            }
            if (actualBarCount == 0) return;

            // Pre-reserve all vertices: 4 vtx + 6 idx per rectangle
            drawList->PrimReserve(actualBarCount * 6, actualBarCount * 4);

            // Bar geometry: center-aligned around `x` (the normalized-mapped
            // frame position) instead of left-aligned. When AudioEngine
            // publishes a lower-precision waveform first (e.g. ~128 peaks)
            // and replaces it with the detail 12000-peak version a moment
            // later, `barWidth` shrinks from ~5px to 1px. Left-aligned bars
            // made the visual centroid (`x + barWidth/2`) drift ~2px left
            // during that swap — the user-visible "main waveform shifts
            // after load" bug. Centering on `x` keeps the visual centroid
            // stable regardless of barWidth; the swap only changes bar
            // thickness, never position. Clip rect absorbs any left-edge
            // overflow on the first bar.
            const float halfBarW = barWidth * 0.5f;
            for (int i = 0; i < (int)bars.size(); i++) {
                float x = bars[i].x;
                float peak = waveform.peaks[bars[i].idx] * hRange * 0.85f * volScale;
                if (peak < 1.0f && waveform.peaks[bars[i].idx] > 0.0001f) peak = 1.0f;
                float halfPeak = peak * 0.5f;

                // Y 坐标 clamp 到波形区域范围
                float yMin = std::clamp(baseY - halfPeak, waveClipMin.y, waveClipMax.y);
                float yMax = std::clamp(baseY + halfPeak, waveClipMin.y, waveClipMax.y);
                if (yMin >= yMax) continue;

                // PrimRect: single batch-optimized quad, centered on x
                drawList->PrimRect(
                    ImVec2(x - halfBarW, yMin),
                    ImVec2(x + halfBarW, yMax),
                    spectralColorAt(x, channel, blockCol)
                );
            }
        };

        // Refine waveform — Pro Tools style asymmetric min/max envelope fill.
        // When minPeaks data is available, draws true positive/negative peaks independently
        // for accurate amplitude visualization. Falls back to symmetric display otherwise.
        auto drawSolidWaveform = [&](float baseY, float hRange, int channel, bool isRight = false) {
            if (visibleFrames < 2 || frameCount < 1) return;

            const int fillAlpha = (int)(waveformAlpha * 245);
            const int edgeAlpha = (int)(waveformAlpha * 255);

            ImU32 solidFillCol = IM_COL32(wR, wG, wB, fillAlpha);
            ImU32 solidEdgeCol = IM_COL32(
                std::min(255, wR + 30), std::min(255, wG + 30), std::min(255, wB + 30), edgeAlpha);
            if (isRight) {
                solidFillCol = IM_COL32(
                    (uint8_t)(wR * 0.85f), (uint8_t)(wG * 0.85f), (uint8_t)(wB * 0.85f), fillAlpha);
                solidEdgeCol = IM_COL32(wR, wG, wB, edgeAlpha);
            }

            const int pixelW = (int)width;
            if (pixelW < 1) return;

            const bool hasMinPeaks = !waveform.minPeaks.empty() &&
                                     waveform.minPeaks.size() == waveform.peaks.size();
            // When minPeaks data is present, drawing spans both positive AND negative peaks.
            // Use 0.425 (= 0.85/2) for hasMinPeaks so peak-to-peak = 2*0.425 = 0.85,
            // and 0.85 for symmetric fallback — both match Block/Line which use peaks*0.85 as total height.
            const float scale = hasMinPeaks ? hRange * 0.425f * volScale : hRange * 0.85f * volScale;

            for (int px = 0; px < pixelW; ++px) {
                const float normS = (float)px / (float)pixelW;
                const float normE = (float)(px + 1) / (float)pixelW;
                int fS = startFrame + (int)(normS * visibleFrames);
                int fE = startFrame + std::max(1, (int)(normE * visibleFrames));
                fS = std::clamp(fS, 0, frameCount - 1);
                fE = std::clamp(fE, fS + 1, frameCount);
                if (fS >= drawableFrameCount) break;
                fE = std::min(fE, drawableFrameCount);
                if (fE <= fS) continue;

                float maxPk = 0.0f;
                float minPk = 0.0f;

                for (int f = fS; f < fE; ++f) {
                    const int df = isReversed ? (frameCount - 1 - f) : f;
                    if (df < 0 || df >= frameCount) continue;
                    const int idx = (nCh > 1) ? (df * nCh + channel) : df;
                    if (idx < 0 || idx >= numPeaks) continue;
                    const float frameNorm = (frameCount > 1)
                        ? std::clamp((float)f / (float)(frameCount - 1), 0.0f, 1.0f)
                        : 0.0f;
                    const float regionGain = regionEnvelopePreviewActive
                        ? ComputeRegionFadeGain(frameNorm, inPoint, outPoint, regionFades.fadeInNorm, regionFades.fadeOutNorm)
                        : 1.0f;

                    const float pk = waveform.peaks[idx] * regionGain;
                    if (pk > maxPk) maxPk = pk;

                    if (hasMinPeaks) {
                        const float mn = waveform.minPeaks[idx] * regionGain;
                        if (mn < minPk) minPk = mn;
                    }
                }

                float yTop, yBot;
                if (hasMinPeaks) {
                    yTop = baseY - maxPk * scale;
                    yBot = baseY - minPk * scale;
                } else {
                    const float half = maxPk * scale * 0.5f;
                    yTop = baseY - half;
                    yBot = baseY + half;
                }

                if (yTop > yBot) std::swap(yTop, yBot);

                // 真正零信号的列跳过 — 零轴线 (zeroAxisCol, ~18201/18235) 透过来即可。
                // 之前用 `const extent` + 后续 `extent<0.4f continue` 会把任何 -46dB 以下
                // 的信号像素一同丢弃，导致 cloth/foley/dialog 在波谷处出现可见黑色空隙。
                const bool hasSignal = (maxPk > 0.0001f || minPk < -0.0001f);
                if (!hasSignal) continue;

                // 有信号但矩形不足 1px 高（如 -40 ~ -60dB 安静段）→ 保底 1px，
                // 视觉上连成 DAW 风格的连续基线。
                if (yBot - yTop < 1.0f) {
                    const float mid = (yTop + yBot) * 0.5f;
                    yTop = mid - 0.5f;
                    yBot = mid + 0.5f;
                }

                const float x = pos.x + (float)px;
                yTop = std::clamp(yTop, waveClipMin.y, waveClipMax.y);
                yBot = std::clamp(yBot, waveClipMin.y, waveClipMax.y);
                if (yTop >= yBot) continue;

                const ImU32 fillColor = spectralColorAt(x + 0.5f, channel, solidFillCol);
                const ImU32 edgeColor = (fillColor & ~IM_COL32_A_MASK) | (solidEdgeCol & IM_COL32_A_MASK);
                drawList->AddRectFilled(
                    ImVec2(x, yTop),
                    ImVec2(x + 1.0f, yBot),
                    fillColor);
                drawList->AddLine(
                    ImVec2(x, yTop),
                    ImVec2(x + 1.0f, yTop),
                    fillColor != solidFillCol ? edgeColor : solidEdgeCol, 1.0f);
                drawList->AddLine(
                    ImVec2(x, yBot),
                    ImVec2(x + 1.0f, yBot),
                    fillColor != solidFillCol ? edgeColor : solidEdgeCol, 1.0f);
            }
        };

        // Choose drawing method based on waveformStyle
        // 0 = 音频块 (block), 1 = 音频线条 (line), 2 = RMS波形, 3 = 精修读数波形
        auto drawChannel = [&](float baseY, float hRange, int channel, bool isRight) {
            switch (waveformStyle) {
                case 0:  // 音频块 - 最快
                    drawBlockWaveform(baseY, hRange, channel, isRight);
                    break;
                case 1:  // 音频线条 - 快
                    drawLineWaveform(baseY, hRange, channel, isRight);
                    break;
                case 2:  // RMS波形 - 中等
                    drawSmoothWaveform(baseY, hRange, channel, isRight);
                    break;
                case 3:  // 精修读数波形 — DAW 风格
                    drawSolidWaveform(baseY, hRange, channel, isRight);
                    break;
                default:
                    drawSmoothWaveform(baseY, hRange, channel, isRight);
                    break;
            }
        };

        if (nCh <= 1) {
            drawList->AddLine(ImVec2(pos.x, centerY), ImVec2(pos.x + width, centerY), zeroAxisCol, 1.0f);
            if (waveformStyle == 3) {
                const ImU32 guideCol = isLightWaveTheme ? IM_COL32(132, 108, 116, 34) : IM_COL32(126, 152, 186, 30);
                const float guideA = waveHeight * 0.25f;
                drawList->AddLine(ImVec2(pos.x, centerY - guideA), ImVec2(pos.x + width, centerY - guideA), guideCol, 1.0f);
                drawList->AddLine(ImVec2(pos.x, centerY + guideA), ImVec2(pos.x + width, centerY + guideA), guideCol, 1.0f);
            }
            drawChannel(centerY, waveHeight, 0, false);
        } else {
            // Multi-channel: split the panel into nCh equal lanes（使用波形区域高度，不含标尺）
            float hEach = waveHeight / (float)nCh;

            for (int ch = 0; ch < nCh; ch++) {
                float laneTop = waveTop + hEach * ch;  // 从波形区域顶部开始（跳过标尺）
                float laneCenter = laneTop + hEach * 0.5f;
                drawList->AddLine(ImVec2(pos.x, laneCenter), ImVec2(pos.x + width, laneCenter), zeroAxisCol, 1.0f);
                if (waveformStyle == 3) {
                    const ImU32 guideCol = isLightWaveTheme ? IM_COL32(132, 108, 116, 30) : IM_COL32(126, 152, 186, 28);
                    const float laneGuide = hEach * 0.25f;
                    drawList->AddLine(ImVec2(pos.x, laneCenter - laneGuide), ImVec2(pos.x + width, laneCenter - laneGuide), guideCol, 1.0f);
                    drawList->AddLine(ImVec2(pos.x, laneCenter + laneGuide), ImVec2(pos.x + width, laneCenter + laneGuide), guideCol, 1.0f);
                }
                drawChannel(laneCenter, hEach, ch, ch > 0);

                // 通道分隔线已移除 — 避免视觉上出现"大黑线"割裂感

                // Channel labels are drawn by the dedicated clickable solo overlay
                // so the waveform does not show duplicate static L/R text.
            }
        }

        // In/Out region overlay & Playhead — 贯穿整个容器高度（含标尺）
        // 切回整体容器 ClipRect 绘制全高度 overlay
        drawList->PopClipRect();
        drawList->PushClipRect(clipMin, clipMax, true);

        // Playhead — subtle single line
        if (playbackPos >= startNorm && playbackPos <= endNorm) {
            float playheadX = mapNormToX(playbackPos);
            ImU32 subtleCol = isLightWaveTheme
                ? IM_COL32(60, 60, 70, 180)
                : IM_COL32(210, 220, 230, 160);
            drawList->AddLine(ImVec2(playheadX, pos.y), ImVec2(playheadX, pos.y + height), subtleCol, 1.2f);
        }
    } else if (!spectralPaint.pending) {
        const char* text = L(Wave_NoAudioLoaded);
        ImVec2 textSize = ImGui::CalcTextSize(text);
        drawList->AddText(ImVec2(pos.x + (width - textSize.x) / 2, centerY - textSize.y / 2),
                          IM_COL32(80, 80, 80, 255), text);
    }

    // Border (边框需要在 ClipRect 外绘制，以便完整显示)
    drawList->PopClipRect();
    drawList->AddRect(pos, ImVec2(pos.x + width, pos.y + height), frameBorderCol);

    ImGui::Dummy(ImVec2(width, height));
}
