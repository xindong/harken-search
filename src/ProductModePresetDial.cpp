// 音效/音乐模式切换，以及工具栏上的列视图预设拨盘。
// 函数体从 main.cpp 原样搬来；入口说明见 ProductModePresetDial.h。

#include "ProductModePresetDial.h"

#include "AppSettingsStore.h"
#include "AppState.h"
#include "BetaFeatureFlags.h"
#include "CoverModule.h"
#include "Database.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "MemoryBudget.h"
#include "MiniWaveTextureCache.h"
#include "ProductEdition.h"
#include "ProductModeRouting.h"
#include "Theme.h"
#include "WindowsMain.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <cmath>
#include <cstdio>
#include <cstring>

// The Mac dial can select Music without exposing the separate beta toggle.
// Windows keeps its column-only wheel and drag behavior.
#ifdef __APPLE__
static constexpr bool kSyncModeOnPresetSelection = true;
#else
static constexpr bool kSyncModeOnPresetSelection = false;
#endif

bool CanUseMusicMode() {
    return HarkenSearch::BetaFeatureFlags::kExposeMusicModeSwitch ||
           (kSyncModeOnPresetSelection && ProductEdition::hasFeature("music_analysis"));
}

// Both hosts consume the queued target after RenderUI and FlushSettingsDirty.
// Keep the cache updates here alongside the file-static waveform caches.
//
// WHY deferred: productMode drives many Music-only branches (Module 2.5 Key+BPM,
// Module 3.5 BPM/TAP, multi-channel waveform). Flipping the flag mid-frame
// desynchronizes SetCursorPos/ItemAdd pairing and trips imgui.cpp:10789 assert.
void ApplyDeferredProductModeChange(AppState& state, ProductMode newMode) {
    if (state.settings.productMode == newMode) return;

    state.settings.productMode = newMode;
    state.lastProductModeSwitchTime = ImGui::GetTime();
    state.lastSelectionOrLoadTime = state.lastProductModeSwitchTime;
    state.albumGrid.needsReload = true;
    state.albumGrid.showTrackList = false;
    state.database.setLibraryType(newMode == ProductMode::Music ? "MUSIC" : "SFX");
    state.coverWall.warmupUntil = state.lastProductModeSwitchTime + 2.5;
    state.coverWall.preRequestCursor = 0;
    state.coverWall.lastPreRequestTotalItems = -1;
    state.coverWall.lastFirstScreenStart = (size_t)-1;
    state.coverWall.lastFirstScreenEnd = 0;
    state.coverWall.requestsThisFrame = 0;
    CoverModule::InvalidateViewportCoverTasks();
    state.waveformCache.clear();
    if (state.memoryBudget) state.memoryBudget->clearEntries(MemoryBudget::CacheType::Waveform);
    state.clearPendingWaveforms();
    state.waveformFailed.clear();
    // Draw commands for this frame can still reference the old waveforms.
    // Both hosts flush these IDs after rendering all viewports.
    for (auto& entry : g_miniWaveTextureCache) {
        g_deferredMiniWaveTextureDeletes.Queue(entry.second.textureId);
    }
    g_miniWaveTextureCache.clear();
    g_pendingMiniWaveTextureScheduler.clear();
    SaveAppSettings(state);
}

void QueueDeferredProductModeChange(AppState& state, ProductMode newMode) {
    if (newMode == ProductMode::Music && !CanUseMusicMode()) {
        state.pendingProductModeToggle = false;
        state.pendingProductModeTarget = -1;
        return;
    }

    if (state.settings.productMode == newMode) {
        state.pendingProductModeToggle = false;
        state.pendingProductModeTarget = -1;
        return;
    }
    state.pendingProductModeToggle = true;
    state.pendingProductModeTarget = static_cast<int>(newMode);
}

static void QueueProductModeSyncForPreset(AppState& state, int presetIdx) {
    if (presetIdx < 0 || presetIdx >= (int)state.columnPresets.size()) return;

    const auto& preset = state.columnPresets[presetIdx];
    ProductMode targetMode = state.settings.productMode;
    if (!aura::TryGetBuiltInPresetProductMode(preset, targetMode)) return;
    QueueDeferredProductModeChange(state, targetMode);
}

void ProcessPendingProductModeToggle(AppState& state) {
    if (!state.pendingProductModeToggle && state.pendingProductModeTarget < 0) return;

    ProductMode targetMode =
        (state.settings.productMode == ProductMode::Music)
            ? ProductMode::SFX
            : ProductMode::Music;
    if (state.pendingProductModeTarget >= 0) {
        targetMode = static_cast<ProductMode>(state.pendingProductModeTarget);
    }
    state.pendingProductModeToggle = false;
    state.pendingProductModeTarget = -1;
    if (targetMode == ProductMode::Music && !CanUseMusicMode()) {
        return;
    }
    ApplyDeferredProductModeChange(state, targetMode);
}

// F-034: Column view preset dial widget.
// Returns true if activeColumnPreset changed.
// Virtual index range: -1 = "+", 0..N-1 = presets, N = "×"
bool RenderPresetDial(AppState& state) {
    using namespace ImGui;

    if (state.columnPresets.empty()) return false;

    const int  N             = (int)state.columnPresets.size();
    const float kWidth       = 160.0f;
    const float kHeight      = GetTextLineHeight() + 8.0f;   // match toolbar height
    const float kItemSpacing = 58.0f;
    const float kFadeW       = 10.0f;   // item alpha fade zone — opaque = [20,140]
    const float kOverlayW    = 28.0f;   // visual overlay gradient width (wider = stronger edge effect)

    ImGuiWindow* window = GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID("##PresetDial");
    const ImVec2 pos = window->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + kWidth, pos.y + kHeight));
    ItemSize(ImVec2(kWidth, kHeight));
    if (!ItemAdd(bb, id)) return false;

    bool changed = false;

// Per-widget animation state
    float* pScroll        = window->StateStorage.GetFloatRef(id, (float)state.activeColumnPreset);
    float* pAddArmedF     = window->StateStorage.GetFloatRef(id + 3, 0.0f);
    float* pDragAccum     = window->StateStorage.GetFloatRef(id + 4, 0.0f);
    float* pLastApplied   = window->StateStorage.GetFloatRef(id + 5, (float)state.activeColumnPreset);

    const float dt = GetIO().DeltaTime;

    auto selectPreset = [&](int index) {
        *pLastApplied = (float)index;
        state.activeColumnPreset = index;
        state.columnViewPreset = state.columnPresets[index].builtIn ? index + 1 : 0;
        state.columnViewPresetDirty = true;
        state.columnPresetDirty = true;
        changed = true;
        if (kSyncModeOnPresetSelection) {
            QueueProductModeSyncForPreset(state, index);
            // The deferred change saves both fields together at frame end.
            if (state.pendingProductModeToggle) return;
        }
        SaveAppSettings(state);
    };

// Drag + scroll wheel handling
    bool hovered, held;
    ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_MouseButtonLeft);

    if (IsItemActivated()) *pDragAccum = 0.0f;

    if (held && IsMouseDragging(ImGuiMouseButton_Left, 1.0f)) {
        float dx = GetIO().MouseDelta.x;
        *pDragAccum += dx;
        *pScroll -= dx / kItemSpacing;
        *pScroll = ImClamp(*pScroll, -1.0f, (float)N);
    } else {
        // Mouse wheel: 0.5 items per tick for responsive feel
        if (hovered) {
            float wheel = GetIO().MouseWheel;
            if (wheel != 0.0f) {
                *pScroll -= wheel * 0.5f;
                *pScroll = ImClamp(*pScroll, -1.0f, (float)N - 1.0f);
            }
        }
        // Snap: lerp toward nearest integer
        float target = roundf(*pScroll);
        target = ImClamp(target, -1.0f, (float)(N - 1));
        *pScroll = ImLerp(*pScroll, target, ImSaturate(10.0f * dt));

        // Apply preset immediately when scroll settles on a new real index.
        int snapIdx = (int)roundf(*pScroll);
        if (fabsf(*pScroll - (float)snapIdx) < 0.08f &&
            snapIdx >= 0 && snapIdx < N &&
            (float)snapIdx != *pLastApplied) {
            selectPreset(snapIdx);
        }
    }

// Release logic (drag)
    if (IsItemDeactivated()) {
        if (fabsf(*pScroll - (-1.0f)) < 0.25f) {
            *pAddArmedF = 1.0f;
        } else {
            int newIdx = (int)roundf(*pScroll);
            newIdx = ImClamp(newIdx, 0, N - 1);
            if (newIdx != state.activeColumnPreset) {
                selectPreset(newIdx);
            }
        }
        *pDragAccum = 0.0f;
    }

// Add preset popup
    if (*pAddArmedF > 0.5f) {
        *pAddArmedF = 0.0f;
        SetNextWindowPos(ImVec2(bb.Min.x, bb.Max.y + 2.0f));
        OpenPopup("##NewPresetPopup");
        *pScroll = -1.0f;  // stay at + while popup is open
    }
    if (BeginPopup("##NewPresetPopup")) {
        static char nameBuf[33] = "";
        SetNextItemWidth(140.0f);
        if (IsWindowAppearing()) {
            SetKeyboardFocusHere();
            nameBuf[0] = '\0';
        }
        bool confirm = InputText(u8"##npname", nameBuf, sizeof(nameBuf),
                                 ImGuiInputTextFlags_EnterReturnsTrue);
        SameLine();
        confirm |= SmallButton(L(Main_SaveSmallBtn));
        if (confirm && nameBuf[0] != '\0') {
            // Snapshot current visible columns from active preset
            ColumnViewPreset np;
            np.name     = nameBuf;
            np.builtIn  = false;
            np.showMeter = false;
            const auto& src = state.columnPresets[state.activeColumnPreset];
            memcpy(np.col, src.col, sizeof(np.col));
            np.showMeter = src.showMeter;
            state.columnPresets.push_back(np);
            state.activeColumnPreset = (int)state.columnPresets.size() - 1;
            state.columnViewPreset   = 0;  // custom
            state.columnPresetDirty  = true;
            state.columnViewPresetDirty = true;
            SaveAppSettings(state);
            changed = true;
            CloseCurrentPopup();
        }
        if (IsKeyPressed(ImGuiKey_Escape)) CloseCurrentPopup();
        EndPopup();
    }

// Right-click context menu: delete preset
    if (IsItemHovered() && IsMouseClicked(ImGuiMouseButton_Right))
        OpenPopup("##PresetContextMenu");
    if (BeginPopup("##PresetContextMenu")) {
        const auto& cur = state.columnPresets[state.activeColumnPreset];
        char delLabel[64];
        snprintf(delLabel, sizeof(delLabel), L(Misc_DeleteQuotedFmt), cur.name.c_str());
        if (cur.builtIn) {
            BeginDisabled();
            MenuItem(delLabel);
            EndDisabled();
            MenuItem(L(Misc_BuiltinPreset), nullptr, false, false);
        } else {
            if (MenuItem(delLabel)) {
                int idx = state.activeColumnPreset;
                state.columnPresets.erase(state.columnPresets.begin() + idx);
                if (state.columnPresets.empty()) {
                    InitDefaultColumnPresets(state);
                    state.activeColumnPreset = 0;
                    state.columnViewPreset   = 1;
                } else {
                    state.activeColumnPreset = ImClamp(idx, 0, (int)state.columnPresets.size() - 1);
                    state.columnViewPreset   = state.columnPresets[state.activeColumnPreset].builtIn
                                               ? state.activeColumnPreset + 1 : 0;
                }
                state.columnPresetDirty     = true;
                state.columnViewPresetDirty = true;
                *pScroll      = (float)state.activeColumnPreset;
                *pLastApplied = (float)state.activeColumnPreset;
                QueueProductModeSyncForPreset(state, state.activeColumnPreset);
                SaveAppSettings(state);
                changed = true;
            }
        }
        EndPopup();
    }

// Drawing
    ImDrawList* dl = GetWindowDrawList();
    const auto& tc = ThemeColors::current();
    // The preset dial stays transparent and borderless. Add only a restrained
    // bottom shadow so the group has lift without becoming a card.
    const float dialShadowMix = 0.38f;
    const ImVec4 dialShadow{
        tc.toolbarBG.x + (tc.chromeBorder.x - tc.toolbarBG.x) * dialShadowMix,
        tc.toolbarBG.y + (tc.chromeBorder.y - tc.toolbarBG.y) * dialShadowMix,
        tc.toolbarBG.z + (tc.chromeBorder.z - tc.toolbarBG.z) * dialShadowMix,
        0.18f};
    ImVec4 dialShadowClear = dialShadow;
    dialShadowClear.w = 0.0f;
    dl->AddRectFilledMultiColor(
        ImVec2(bb.Min.x + 10.0f, bb.Max.y - 0.5f),
        ImVec2(bb.Max.x - 10.0f, bb.Max.y + 2.5f),
        GetColorU32(dialShadowClear), GetColorU32(dialShadowClear),
        GetColorU32(dialShadow), GetColorU32(dialShadow));
    const float cx = bb.Min.x + kWidth * 0.5f;
    const float cy = bb.Min.y + kHeight * 0.5f;

    // No background — transparent, toolbar color shows through
    dl->PushClipRect(bb.Min, bb.Max, true);

    // 1. Center tick marks (top + bottom) — subtle accent indicator
    {
        ImVec4 tickVec = tc.presetDialAccent;
        tickVec.w = 0.35f;
        ImU32 tickCol = GetColorU32(tickVec);
        dl->AddRectFilled(ImVec2(cx - 0.75f, bb.Min.y + 2), ImVec2(cx + 0.75f, bb.Min.y + 5), tickCol);
        dl->AddRectFilled(ImVec2(cx - 0.75f, bb.Max.y - 5), ImVec2(cx + 0.75f, bb.Max.y - 2), tickCol);
    }

    // 2. Items: virtual index -1 = "+", 0..N-1 = presets
    for (int vi = -1; vi <= N - 1; ++vi) {
        float dist = fabsf((float)vi - *pScroll);
        if (dist > 2.5f) continue;

        float xpos = cx + ((float)vi - *pScroll) * kItemSpacing;

        // Edge fade: items near left/right boundary fade out
        float edgeFadeL = ImSaturate((xpos - bb.Min.x - kFadeW) / kFadeW);
        float edgeFadeR = ImSaturate((bb.Max.x - kFadeW - xpos) / kFadeW);
        float edgeAlpha = edgeFadeL * edgeFadeR;

        const char* label  = (vi == -1) ? "+" : state.columnPresets[vi].name.c_str();
        bool        isPlus = (vi == -1);
        ImVec2      tsz    = CalcTextSize(label);
        float       ty     = cy - tsz.y * 0.5f;

        if (!isPlus && dist < 0.12f) {
            // Active preset: bright text + bottom underline
            ImU32 textCol = GetColorU32(tc.presetDialCardActiveText);
            dl->AddText(ImVec2(xpos - tsz.x * 0.5f, ty), textCol, label);

            // Fade-edge underline: two triangles to simulate gradient
            float lx = xpos - tsz.x * 0.5f - 4;
            float rx = xpos + tsz.x * 0.5f + 4;
            float uy = bb.Max.y - 2;
            ImVec4 accentV = tc.presetDialAccent;
            ImU32 accentSolid = GetColorU32(accentV);
            accentV.w = 0.0f;
            ImU32 accentFade  = GetColorU32(accentV);
            float mid = (lx + rx) * 0.5f;
            // left half: fade-in
            dl->AddRectFilledMultiColor(
                ImVec2(lx, uy - 0.75f), ImVec2(mid, uy + 0.75f),
                accentFade, accentSolid, accentSolid, accentFade);
            // right half: fade-out
            dl->AddRectFilledMultiColor(
                ImVec2(mid, uy - 0.75f), ImVec2(rx, uy + 0.75f),
                accentSolid, accentFade, accentFade, accentSolid);
        } else {
            // Inactive preset or + action
            float distAlpha = ImSaturate(1.0f - dist * 0.42f);
            float totalAlpha = distAlpha * edgeAlpha;
            ImU32 col;
            if (isPlus) {
                ImVec4 cv = tc.presetDialAccent;
                cv.w = totalAlpha * 0.70f;
                col = GetColorU32(cv);
            } else {
                ImVec4 cv = tc.presetDialCardInactiveText;
                cv.w *= totalAlpha;
                col = GetColorU32(cv);
            }
            float yOff = isPlus ? 0.0f : dist * 1.5f;
            dl->AddText(ImVec2(xpos - tsz.x * 0.5f, ty + yOff), col, label);
        }
    }

    dl->PopClipRect();

    // 3. Edge fade overlay (drawn outside clip so it covers text cleanly)
    {
        ImU32 bgCol  = GetColorU32(ImGuiCol_MenuBarBg); // match toolbar
        // Try to get exact toolbar bg if accessible; this is a close proxy
        ImVec4 tbVec = tc.toolbarBG;
        ImU32  tbSolid = GetColorU32(tbVec);
        tbVec.w = 0.0f;
        ImU32 tbFade = GetColorU32(tbVec);
        // Left fade
        dl->AddRectFilledMultiColor(
            bb.Min, ImVec2(bb.Min.x + kOverlayW, bb.Max.y),
            tbSolid, tbFade, tbFade, tbSolid);
        // Right fade
        dl->AddRectFilledMultiColor(
            ImVec2(bb.Max.x - kOverlayW, bb.Min.y), bb.Max,
            tbFade, tbSolid, tbSolid, tbFade);
        (void)bgCol;
    }

    return changed;
}
