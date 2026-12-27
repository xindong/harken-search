#pragma once

#include "BundledUiFonts.h"
#include "SettingsDialogState.h"
#include "Theme.h"
#include "UIRenderer.h"
#include "imgui_impl_opengl3.h"
#include "ui/UiScale.h"

inline ImVec4 GetThemeClearColor() {
    const ImVec4 bg = ThemeColors::current().mainWindowBG;
    if (bg.w > 0.0f) {
        return bg;
    }
    return ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
}

inline void RebuildImGuiFontsForSizePx(float chromePx, float readingPx, float listPx,
                                      const UiFontFamilies& families) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    LoadUiFonts(io, chromePx, readingPx, listPx, families);
    // Dynamic atlases submit their texture changes through the renderer.
    // A legacy Build() before the first NewFrame preloads the wrong atlas.
    if (io.BackendFlags & ImGuiBackendFlags_RendererHasTextures) return;
    io.Fonts->Build();
    // Recreate GPU resources (OpenGL backend). Fonts texture is part of device objects.
    ImGui_ImplOpenGL3_DestroyDeviceObjects();
    ImGui_ImplOpenGL3_CreateDeviceObjects();
}

inline int SnapUiFontSizePx(int px) {
    int best = kFontSteps[0];
    int bestDist = abs(px - best);
    for (int i = 1; i < kFontStepCount; ++i) {
        int d = abs(px - kFontSteps[i]);
        if (d < bestDist) {
            best = kFontSteps[i];
            bestDist = d;
        }
    }
    return best;
}

// Update only between frames, after applying the draft and before backend NewFrame.
inline void UpdateImGuiUiScaleSchemeB(const AppState& state, float dpiScale) {
    static float s_lastRebuiltReadingPx = -1.0f;
    static float s_lastRebuiltListPx    = -1.0f;
    static UiFontFamilies s_lastFontFamilies;
    static int s_lastTheme = -9999;
    static bool s_lastUseCustom = false;
    static float s_lastDpiScale = 0.0f;

    const int requestedReading = SnapUiFontSizePx(std::clamp(state.settings.readingFontSize, 10, kMaxReadingFontPx));
    const int requestedList    = SnapUiFontSizePx(std::clamp(state.settings.listFontSize, 10, kMaxListFontPx));
    const int themeNow = (int)state.settings.theme;
    const bool useCustomNow = state.settings.useCustomColors;

    ImGuiIO& io = ImGui::GetIO();
    io.FontGlobalScale = 1.0f;

    // Application-level interface scale. Published before NewFrame so the whole
    // UI reads one composed multiplier; FontScaleMain is ImGui's own "the app was
    // scaled" knob, which keeps text crisp at any ratio.
    static int s_lastInterfacePercent = -1;
    const int interfacePercent =
        aura::ui::dpi::ResolveInterfaceScalePercent(state.settings.uiScalePercent);
    const float interfaceScale = aura::ui::dpi::InterfaceScaleFactor(interfacePercent);
    aura::ui::dpi::SetInterfaceScalePercent(interfacePercent);
    ImGui::GetStyle().FontScaleMain = interfaceScale;
    const bool interfaceChanged = s_lastInterfacePercent != interfacePercent;
    s_lastInterfacePercent = interfacePercent;

    const float chromeScale =
        ((float)kChromeFontPx / kTypographyBasePx) * dpiScale * interfaceScale;
    const bool dpiChanged = dpiScale != s_lastDpiScale;

    const bool needFontRebuild = (s_lastRebuiltReadingPx != (float)requestedReading) ||
                                 (s_lastRebuiltListPx    != (float)requestedList) ||
                                 !(s_lastFontFamilies == state.settings.uiFontFamilies);
    if (needFontRebuild) {
        RebuildImGuiFontsForSizePx((float)kChromeFontPx, (float)requestedReading, (float)requestedList,
                                   state.settings.uiFontFamilies);
        s_lastRebuiltReadingPx = (float)requestedReading;
        s_lastRebuiltListPx    = (float)requestedList;
        s_lastFontFamilies = state.settings.uiFontFamilies;
    }

    const bool themeChanged = (themeNow != s_lastTheme) || (useCustomNow != s_lastUseCustom);
    const bool chromePending = ThemeColors::hasPendingUiChromeResync();

    if (themeChanged || needFontRebuild || chromePending || dpiChanged || interfaceChanged) {
        const bool editorPreviewChromeOnly =
            !themeChanged && !needFontRebuild && state.showThemeEditor &&
            ThemeColors::customized();
        if (editorPreviewChromeOnly) {
            ThemeColors::applyToImGui();
            ImGui::GetStyle().ScaleAllSizes(chromeScale);
            ThemeColors::discardPendingUiChromeResync();
        } else {
            ApplyThemeForSettings(state, chromeScale);
        }
        s_lastTheme = themeNow;
        s_lastUseCustom = useCustomNow;
        s_lastDpiScale = dpiScale;
    }
    ImGui::GetStyle().FontScaleDpi = dpiScale;
}
