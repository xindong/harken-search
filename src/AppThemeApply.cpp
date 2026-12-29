// 把当前主题写进 ImGui 样式、波形颜色和旧的 COLOR_* 全局量。
// 函数体从 main.cpp 原样搬来；ApplyTheme 等入口声明在 UIRenderer.h。

#include "AppThemeApply.h"

#include "AppState.h"
#include "BuildConfig.h"
#include "BuiltinThemeScheme.h"
#include "DiagnosticsLogger.h"
#include "MiniWaveTextureCache.h"
#include "SettingsDialogState.h"
#include "Theme.h"
#include "ThemeLibraryFiles.h"
#include "ThemeSchedule.h"
#include "UIRenderer.h"
#include "Utils.h"
#include "platform/filesystem.h"
#include "platform/harken_user_data_layout.h"
#include "ui/MistBlueChrome.h"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

static ImU32 g_lastAppliedWaveformColor = 0;  // 用于检测颜色变化，自动清除纹理缓存

// Sync legacy globals FROM ThemeColorScheme (read-only mirror).
// Legacy vars are kept for backward compat; ThemeColorScheme is the sole source of truth.
static void SyncLegacyColorsFromTheme() {
    const auto& t = ThemeColors::current();
    COLOR_BG_DARK      = t.mainWindowBG;
    COLOR_BG_PANEL     = t.resultsBG;
    COLOR_ACCENT       = t.resultsSelection;
    COLOR_ACCENT_DIM   = ImVec4(t.resultsSelection.x, t.resultsSelection.y, t.resultsSelection.z, 0.72f);
    COLOR_TEXT         = t.interfaceText;
    COLOR_TEXT_DIM     = ImVec4(t.interfaceText.x * 0.6f, t.interfaceText.y * 0.6f, t.interfaceText.z * 0.6f, 1.0f);
    COLOR_SELECTED     = t.resultsSelection;
    COLOR_WAVEFORM_BG  = t.waveformBG;
    COLOR_WAVEFORM     = t.waveformColor;
}

const char* ThemeDiagName(AppTheme theme) {
    switch (theme) {
        case AppTheme::Dark:      return "InkDark";
        case AppTheme::Ocean:     return "Aurora";
        case AppTheme::RoseCedar: return "RoseCedar";
        case AppTheme::LapisBlue: return "LapisBlue";
        case AppTheme::JadeMist:  return "JadeMist";
        case AppTheme::Custom:    return "Custom";
        default: return "Other";
    }
}

void AppendThemeTraceLineMain(const std::string& line) {
#if AURA_INTERNAL_BETA
    // 内测版：不生成游离的主题路径跟踪日志
    (void)line;
    return;
#else
    try {
        Platform::FileSystem::AppendFileText(
            GetExeDirUtf8() + "\\theme_path_trace.log", line + '\n');
    } catch (...) {
    }
#endif
}

static void LogThemeStockSwitchSnapshot(
    const char* stage,
    AppTheme fromTheme,
    AppTheme toTheme,
    bool useCustomColors,
    bool customized) {
    auto& diag = DiagnosticsLogger::instance();
    if (!diag.isEnabled()) {
        diag.setEnabled(true);
    }
    const ThemeColorScheme& scheme = ThemeColors::current();
    const ImGuiStyle& style = ImGui::GetStyle();
    char buf[320];
    std::snprintf(
        buf, sizeof(buf),
        "StockSwitch %s from=%s(%d) to=%s(%d) useCustom=%d customized=%d schemeWin=%.3f/%.3f/%.3f schemeInfo=%.3f/%.3f/%.3f styleWin=%.3f/%.3f/%.3f styleChild=%.3f/%.3f/%.3f",
        stage ? stage : "unknown",
        ThemeDiagName(fromTheme),
        (int)fromTheme,
        ThemeDiagName(toTheme),
        (int)toTheme,
        useCustomColors ? 1 : 0,
        customized ? 1 : 0,
        scheme.mainWindowBG.x, scheme.mainWindowBG.y, scheme.mainWindowBG.z,
        scheme.metadataPanelBG.x, scheme.metadataPanelBG.y, scheme.metadataPanelBG.z,
        style.Colors[ImGuiCol_WindowBg].x, style.Colors[ImGuiCol_WindowBg].y, style.Colors[ImGuiCol_WindowBg].z,
        style.Colors[ImGuiCol_ChildBg].x, style.Colors[ImGuiCol_ChildBg].y, style.Colors[ImGuiCol_ChildBg].z);
    diag.logSystem("Theme", buf);
    AppendThemeTraceLineMain(std::string("Theme ") + buf);
}

// SECTION 10 - Theme System

// Apply theme based on current setting
void ApplyTheme(AppTheme theme) {
    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* colors = style.Colors;
    auto mixStyleColor = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    auto imU32ToVec4 = [](ImU32 c) -> ImVec4 {
        return ImVec4(
            ((c >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f,
            ((c >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f,
            ((c >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f,
            ((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f);
    };

    // Common style settings — stock/custom/editor all share one baseline.
    ThemeColors::applyStyleBaseline(style);

    colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);

    // Built-in preset themes — all colors are hardcoded; no external files required.
    if (theme == AppTheme::Dark      || theme == AppTheme::Ocean   ||
        theme == AppTheme::RoseCedar || theme == AppTheme::LapisBlue ||
        theme == AppTheme::JadeMist) {
        // Stock themes are still represented by ThemeColors::current() so every
        // token-aware surface reads the same palette, but they must not set the
        // "customized" flag.  Settings uses that flag to distinguish stock cards
        // from user themes; marking stock as customized makes first-click and
        // second-click theme applications diverge.
        ThemeColors::current() = MakeBuiltinScheme(theme);
        ThemeColors::deactivateCustomTheme();
        ThemeColors::applyToImGui();
        if (theme == AppTheme::LapisBlue) MistBlueChrome::Apply(colors, ThemeColors::current());
        ThemeColors::markPendingUiChromeResync();
        SyncLegacyColorsFromTheme();
        return;
    }

    switch (theme) {
        case AppTheme::Dark:
        default:
            // Dark theme - warm-tinted near-black (option B: keep blue, +8% red warmth).
            colors[ImGuiCol_WindowBg] = ImVec4(0.051f, 0.059f, 0.078f, 1.0f);     // #0D0F14 warm-dark
            colors[ImGuiCol_ChildBg] = ImVec4(0.082f, 0.098f, 0.137f, 1.0f);      // lifted for distinct file-list region vs WindowBg
            colors[ImGuiCol_PopupBg] = ImVec4(0.075f, 0.090f, 0.121f, 0.98f);     // #13171F popups
            // Border — subtle panel separator (modern: hierarchy via fill depth, not wireframes)
            colors[ImGuiCol_Border] = ImVec4(0.305f, 0.435f, 0.655f, 0.18f);
            colors[ImGuiCol_BorderShadow] = ImVec4(0.018f, 0.026f, 0.040f, 0.38f);
            colors[ImGuiCol_FrameBg] = ImVec4(0.105f, 0.137f, 0.188f, 0.86f);     // input fields — clearly above ChildBg
            colors[ImGuiCol_FrameBgHovered] = ImVec4(0.125f, 0.163f, 0.224f, 0.92f);
            colors[ImGuiCol_FrameBgActive] = ImVec4(0.145f, 0.188f, 0.255f, 0.96f);
            colors[ImGuiCol_TitleBg] = ImVec4(0.039f, 0.055f, 0.078f, 1.0f);      // title bar
            colors[ImGuiCol_TitleBgActive] = ImVec4(0.055f, 0.078f, 0.110f, 1.0f);
            colors[ImGuiCol_MenuBarBg] = ImVec4(0.070f, 0.086f, 0.118f, 1.0f);    // menu bar
            colors[ImGuiCol_Header] = ImVec4(0.090f, 0.125f, 0.173f, 0.72f);      // list item bg
            colors[ImGuiCol_HeaderHovered] = ImVec4(0.120f, 0.169f, 0.235f, 0.86f);
            colors[ImGuiCol_HeaderActive] = ImVec4(0.149f, 0.310f, 0.471f, 1.0f); // #264F78 selection blue
            colors[ImGuiCol_Button] = ImVec4(0.092f, 0.129f, 0.180f, 0.70f);      // button bg
            colors[ImGuiCol_ButtonHovered] = ImVec4(0.118f, 0.163f, 0.224f, 0.84f);
            colors[ImGuiCol_ButtonActive] = ImVec4(0.149f, 0.310f, 0.471f, 1.0f); // #264F78 blue active
            colors[ImGuiCol_Tab] = ImVec4(0.047f, 0.067f, 0.094f, 1.0f);
            colors[ImGuiCol_TabHovered] = ImVec4(0.082f, 0.114f, 0.157f, 1.0f);
            colors[ImGuiCol_TabActive] = ImVec4(0.067f, 0.090f, 0.125f, 1.0f);
            colors[ImGuiCol_SliderGrab] = ImVec4(0.337f, 0.612f, 0.839f, 1.0f);   // #569CD6 blue slider
            colors[ImGuiCol_SliderGrabActive] = ImVec4(0.400f, 0.700f, 0.900f, 1.0f);
            colors[ImGuiCol_Text] = ImVec4(0.902f, 0.929f, 0.953f, 1.0f);         // #E6EDF3 L1 near-white
            colors[ImGuiCol_TextDisabled] = ImVec4(0.420f, 0.460f, 0.520f, 1.0f); // ~#6B7585 lifted for WCAG AA secondary text
            colors[ImGuiCol_TableHeaderBg] = ImVec4(0.062f, 0.086f, 0.122f, 1.0f);
            colors[ImGuiCol_TableBorderStrong] = ImVec4(0.300f, 0.435f, 0.655f, 0.28f);
            colors[ImGuiCol_TableBorderLight] = ImVec4(0.250f, 0.361f, 0.545f, 0.16f);
            colors[ImGuiCol_TableRowBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
            colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.02f); // 极细微隔行
            // 滚动条 — 默认可见（alpha 0.18），hover 加亮，确保可找到
            colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);    // 轨道透明
            colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.55f, 0.65f, 0.82f, 0.18f);
            colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.55f, 0.65f, 0.82f, 0.36f);
            colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.34f, 0.61f, 0.84f, 0.60f);
            // 分隔线 — 默认隐藏，hover/active 时显示
            colors[ImGuiCol_Separator] = ImVec4(0.286f, 0.412f, 0.620f, 0.20f);
            colors[ImGuiCol_SeparatorHovered] = ImVec4(0.352f, 0.502f, 0.753f, 0.50f);
            colors[ImGuiCol_SeparatorActive] = ImVec4(0.366f, 0.522f, 0.784f, 0.72f);
            // ResizeGrip
            colors[ImGuiCol_ResizeGrip] = ImVec4(0.34f, 0.61f, 0.84f, 0.20f);
            colors[ImGuiCol_ResizeGripHovered] = ImVec4(0.34f, 0.61f, 0.84f, 0.50f);
            colors[ImGuiCol_ResizeGripActive] = ImVec4(0.34f, 0.61f, 0.84f, 0.80f);
            colors[ImGuiCol_CheckMark] = ImVec4(0.34f, 0.61f, 0.84f, 1.0f);
            // 默认深蓝：波形与主题冷色调统一
            g_waveformColor = IM_COL32(175, 215, 255, 255);    // #AFD7FF
            g_waveformBgColor = IM_COL32(11, 15, 21, 255);     // 近黑 #0B0F15
            g_waveformRmsColor = IM_COL32(56, 122, 210, 180);  // 深蓝 RMS
            g_miniWaveColor = g_waveformColor;
            g_miniWaveBgColor = IM_COL32(0, 0, 0, 0);
            break;

        case AppTheme::Ocean:
            // Ocean Theme — 深海钢蓝版，去荧光，保留水感
            // 背景：深渊蓝 | 面板：暗海蓝 | 强调色：钢蓝 #3A82BD | 边框：雾蓝

            // 1. 背景层
            colors[ImGuiCol_WindowBg]  = ImVec4(0.028f, 0.044f, 0.071f, 1.000f);    // #071122
            colors[ImGuiCol_ChildBg]   = ImVec4(0.057f, 0.094f, 0.149f, 1.000f);    // lifted for distinct file-list area
            colors[ImGuiCol_PopupBg]   = ImVec4(0.063f, 0.102f, 0.157f, 0.970f);    // #101A28

            // 2. 边框：雾蓝
            colors[ImGuiCol_Border]       = ImVec4(0.141f, 0.231f, 0.361f, 0.500f); // fog-blue
            colors[ImGuiCol_BorderShadow] = ImVec4(0.000f, 0.000f, 0.000f, 0.000f);

            // 3. 输入框
            colors[ImGuiCol_FrameBg]        = ImVec4(0.098f, 0.153f, 0.224f, 0.900f);
            colors[ImGuiCol_FrameBgHovered] = ImVec4(0.141f, 0.216f, 0.314f, 0.960f);
            colors[ImGuiCol_FrameBgActive]  = ImVec4(0.180f, 0.380f, 0.580f, 0.700f); // was 0.28 — nearly invisible

            colors[ImGuiCol_TitleBg]       = ImVec4(0.028f, 0.044f, 0.071f, 1.000f);
            colors[ImGuiCol_TitleBgActive] = ImVec4(0.047f, 0.078f, 0.122f, 1.000f);
            colors[ImGuiCol_MenuBarBg]     = ImVec4(0.047f, 0.078f, 0.122f, 1.000f);

            // 4. 强调色：钢蓝 #3A82BD（非荧光青）
            colors[ImGuiCol_Header]        = ImVec4(0.180f, 0.380f, 0.580f, 0.340f);
            colors[ImGuiCol_HeaderHovered] = ImVec4(0.230f, 0.460f, 0.670f, 0.500f);
            colors[ImGuiCol_HeaderActive]  = ImVec4(0.230f, 0.510f, 0.740f, 0.800f);

            colors[ImGuiCol_Button]        = ImVec4(0.110f, 0.180f, 0.275f, 1.000f);
            colors[ImGuiCol_ButtonHovered] = ImVec4(0.180f, 0.360f, 0.550f, 0.700f);
            colors[ImGuiCol_ButtonActive]  = ImVec4(0.230f, 0.510f, 0.740f, 1.000f);

            colors[ImGuiCol_Tab]        = ImVec4(0.047f, 0.078f, 0.122f, 1.000f);
            colors[ImGuiCol_TabHovered] = ImVec4(0.160f, 0.340f, 0.520f, 0.450f);
            colors[ImGuiCol_TabActive]  = ImVec4(0.190f, 0.400f, 0.600f, 0.750f);

            colors[ImGuiCol_SliderGrab]       = ImVec4(0.230f, 0.510f, 0.740f, 1.000f);
            colors[ImGuiCol_SliderGrabActive] = ImVec4(0.320f, 0.590f, 0.820f, 1.000f);

            // 5. 文字
            colors[ImGuiCol_Text]         = ImVec4(0.890f, 0.922f, 0.957f, 1.000f);
            colors[ImGuiCol_TextDisabled] = ImVec4(0.420f, 0.490f, 0.580f, 1.000f); // WCAG AA

            // 6. 表格与分割线
            colors[ImGuiCol_TableHeaderBg]     = ImVec4(0.047f, 0.078f, 0.122f, 1.000f);
            colors[ImGuiCol_TableBorderStrong] = ImVec4(0.141f, 0.231f, 0.361f, 0.620f);
            colors[ImGuiCol_TableBorderLight]  = ImVec4(0.141f, 0.231f, 0.361f, 0.220f);
            colors[ImGuiCol_TableRowBg]        = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
            colors[ImGuiCol_TableRowBgAlt]     = ImVec4(1.0f, 1.0f, 1.0f, 0.015f);

            colors[ImGuiCol_ScrollbarBg]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
            colors[ImGuiCol_ScrollbarGrab]        = ImVec4(0.180f, 0.310f, 0.470f, 0.440f);
            colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.230f, 0.420f, 0.620f, 0.620f);
            colors[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.230f, 0.510f, 0.740f, 0.850f);

            colors[ImGuiCol_Separator]        = ImVec4(0.141f, 0.231f, 0.361f, 0.380f);
            colors[ImGuiCol_SeparatorHovered] = ImVec4(0.230f, 0.420f, 0.620f, 0.700f);
            colors[ImGuiCol_SeparatorActive]  = ImVec4(0.230f, 0.510f, 0.740f, 1.000f);

            colors[ImGuiCol_CheckMark] = ImVec4(0.230f, 0.510f, 0.740f, 1.000f);

            // 7. 波形：钢蓝色调，去荧光
            g_waveformColor    = IM_COL32(70, 150, 215, 255);
            g_waveformBgColor  = IM_COL32(7, 11, 18, 255);
            g_waveformRmsColor = IM_COL32(45, 100, 160, 175);
            g_miniWaveColor    = g_waveformColor;
            g_miniWaveBgColor  = IM_COL32(0, 0, 0, 0);
            break;

        // [已移除] Sunset / Cartoon / Kitty / Bamboo / Gray / ElectricBlue / Sakura (all purged)

        case AppTheme::RoseCedar: {
            const ImVec4 bgBase      = ImVec4(0.906f, 0.890f, 0.912f, 1.00f); // #E7E3E9 lavender-cool drift
            const ImVec4 bgPanel     = ImVec4(0.945f, 0.933f, 0.954f, 1.00f); // #F1EEF4 pearl lavender
            const ImVec4 borderColor = ImVec4(0.800f, 0.769f, 0.820f, 1.00f); // #CCC4D1 blue-gray border
            const ImVec4 textMain    = ImVec4(0.200f, 0.140f, 0.160f, 1.00f); // #332329
            const ImVec4 textMuted   = ImVec4(0.450f, 0.380f, 0.410f, 1.00f); // #736168
            const ImVec4 accent      = ImVec4(0.620f, 0.300f, 0.420f, 1.00f); // #9E4D6B deepened for WCAG AA (4.1:1 on bgBase)
            const ImVec4 accentBlue  = ImVec4(0.510f, 0.710f, 0.878f, 1.00f); // #82B5E0 ice periwinkle (secondary)
            const ImVec4 accentSoft  = ImVec4(0.902f, 0.820f, 0.843f, 1.00f); // #E6D1D7 (button hover, frame active)
            const ImVec4 hoverBg     = ImVec4(0.856f, 0.818f, 0.882f, 1.00f); // blue-lavender hover — +5.5% contrast from bgBase
            const ImVec4 selectedBg  = ImVec4(0.842f, 0.710f, 0.762f, 1.00f); // deeper rose — clearly distinct from hover

            colors[ImGuiCol_Text]                  = textMain;
            colors[ImGuiCol_TextDisabled]          = textMuted;
            colors[ImGuiCol_WindowBg]              = bgPanel;
            colors[ImGuiCol_ChildBg]               = bgBase;
            colors[ImGuiCol_PopupBg]               = bgPanel;
            colors[ImGuiCol_Border]                = borderColor;
            colors[ImGuiCol_BorderShadow]          = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

            colors[ImGuiCol_FrameBg]               = ImVec4(0.978f, 0.972f, 0.984f, 1.0f); // near-white — clearly above bgBase/ChildBg
            colors[ImGuiCol_FrameBgHovered]        = hoverBg;
            colors[ImGuiCol_FrameBgActive]         = accentSoft;
            colors[ImGuiCol_TitleBg]               = bgPanel;
            colors[ImGuiCol_TitleBgActive]         = bgPanel;
            colors[ImGuiCol_TitleBgCollapsed]      = bgPanel;
            colors[ImGuiCol_MenuBarBg]             = bgPanel;

            colors[ImGuiCol_ScrollbarBg]           = bgBase;
            colors[ImGuiCol_ScrollbarGrab]         = borderColor;
            colors[ImGuiCol_ScrollbarGrabHovered]  = accentBlue;
            colors[ImGuiCol_ScrollbarGrabActive]   = accent;

            colors[ImGuiCol_CheckMark]             = accent;
            colors[ImGuiCol_SliderGrab]            = accent;
            colors[ImGuiCol_SliderGrabActive]      = textMain;

            colors[ImGuiCol_Button]                = hoverBg;
            colors[ImGuiCol_ButtonHovered]         = accentSoft;
            colors[ImGuiCol_ButtonActive]          = accent;

            colors[ImGuiCol_Header]                = selectedBg;  // selected row — clearly rose
            colors[ImGuiCol_HeaderHovered]         = hoverBg;     // hover — blue-lavender
            colors[ImGuiCol_HeaderActive]          = accent;      // click — deep rose accent

            colors[ImGuiCol_Separator]             = borderColor;
            colors[ImGuiCol_SeparatorHovered]      = accentSoft;
            colors[ImGuiCol_SeparatorActive]       = accent;

            colors[ImGuiCol_ResizeGrip]            = borderColor;
            colors[ImGuiCol_ResizeGripHovered]     = accentSoft;
            colors[ImGuiCol_ResizeGripActive]      = accent;

            colors[ImGuiCol_Tab]                   = hoverBg;
            colors[ImGuiCol_TabHovered]            = accentSoft;
            colors[ImGuiCol_TabActive]             = selectedBg;
            colors[ImGuiCol_TabUnfocused]          = bgBase;
            colors[ImGuiCol_TabUnfocusedActive]    = borderColor;

            colors[ImGuiCol_TableHeaderBg]         = hoverBg;
            colors[ImGuiCol_TableBorderStrong]     = borderColor;
            colors[ImGuiCol_TableBorderLight]      = ImVec4(borderColor.x, borderColor.y, borderColor.z, 0.68f);
            colors[ImGuiCol_TableRowBg]            = ImVec4(0, 0, 0, 0);
            colors[ImGuiCol_TableRowBgAlt]         = ImVec4(0.979f, 0.953f, 0.958f, 0.65f);
            colors[ImGuiCol_TextSelectedBg]        = ImVec4(accent.x, accent.y, accent.z, 0.24f);

            colors[ImGuiCol_NavHighlight]          = accent;

            style.WindowRounding    = 10.0f;
            style.ChildRounding     = 10.0f;
            style.FrameRounding     = 10.0f;
            style.PopupRounding     = 8.0f;
            style.ScrollbarRounding = 12.0f;
            style.GrabRounding      = 10.0f;
            style.TabRounding       = 8.0f;
            style.WindowBorderSize  = 1.0f;
            style.ChildBorderSize   = 1.0f;
            style.PopupBorderSize   = 1.0f;
            style.FrameBorderSize   = 1.0f;
            style.WindowPadding     = ImVec2(12.0f, 12.0f);
            style.FramePadding      = ImVec2(12.0f, 6.0f);
            style.ItemSpacing       = ImVec2(8.0f, 6.0f);
            style.ItemInnerSpacing  = ImVec2(6.0f, 6.0f);
            style.ScrollbarSize     = 12.0f;

            g_waveformColor    = IM_COL32(90, 130, 185, 255);  // cornflower blue — ice-blue fusion
            g_waveformBgColor  = IM_COL32(252, 249, 250, 255);
            g_waveformRmsColor = IM_COL32(120, 155, 200, 130); // ice blue RMS
            g_miniWaveColor = g_waveformColor;
            g_miniWaveBgColor = IM_COL32(0, 0, 0, 0);
            break;
        }

    const float windowLuma = colors[ImGuiCol_WindowBg].x * 0.299f +
                             colors[ImGuiCol_WindowBg].y * 0.587f +
                             colors[ImGuiCol_WindowBg].z * 0.114f;
    const bool isLightWindowTheme = windowLuma >= 0.72f;
    const ImVec4 scrimBase = mixStyleColor(
        mixStyleColor(colors[ImGuiCol_WindowBg], colors[ImGuiCol_PopupBg], 0.54f),
        colors[ImGuiCol_Border],
        isLightWindowTheme ? 0.06f : 0.14f);
    colors[ImGuiCol_NavWindowingDimBg] = ImVec4(scrimBase.x, scrimBase.y, scrimBase.z, isLightWindowTheme ? 0.14f : 0.24f);
    colors[ImGuiCol_ModalWindowDimBg]  = ImVec4(scrimBase.x, scrimBase.y, scrimBase.z, isLightWindowTheme ? 0.22f : 0.36f);
    }

    // 全主题交互同步：Dark/Ocean 强调色覆盖
    if (theme == AppTheme::Dark) {
        ImVec4 acc(0.34f, 0.61f, 0.84f, 1.0f);
        colors[ImGuiCol_HeaderHovered] = ImVec4(acc.x, acc.y, acc.z, 0.25f);
        colors[ImGuiCol_HeaderActive]  = ImVec4(acc.x, acc.y, acc.z, 0.45f);
    } else if (theme == AppTheme::Ocean) {
        ImVec4 acc(0.00f, 0.74f, 0.83f, 1.0f);
        colors[ImGuiCol_HeaderHovered] = ImVec4(acc.x, acc.y, acc.z, 0.25f);
        colors[ImGuiCol_HeaderActive]  = ImVec4(acc.x, acc.y, acc.z, 0.45f);
    }

// Sync stock theme → ThemeColorScheme so tokens always match
    // This allows three-panel code to read ThemeColors::current() unconditionally.
    if (!ThemeColors::customized()) {
        auto& cs = ThemeColors::current();
        cs.mainWindowBG       = colors[ImGuiCol_WindowBg];
        cs.menuBarBG          = colors[ImGuiCol_MenuBarBg];
        cs.menuText           = colors[ImGuiCol_Text];
        cs.frameBgBase        = ImVec4(colors[ImGuiCol_FrameBg].x, colors[ImGuiCol_FrameBg].y, colors[ImGuiCol_FrameBg].z, 1.0f);
        cs.chromeBorder       = ImVec4(colors[ImGuiCol_Border].x, colors[ImGuiCol_Border].y, colors[ImGuiCol_Border].z, 1.0f);
        cs.popupBG            = colors[ImGuiCol_PopupBg];
        cs.toolbarBG          = ImVec4(colors[ImGuiCol_MenuBarBg].x, colors[ImGuiCol_MenuBarBg].y, colors[ImGuiCol_MenuBarBg].z, 1.0f);
        cs.toolbarAccent      = ImVec4(colors[ImGuiCol_HeaderActive].x, colors[ImGuiCol_HeaderActive].y, colors[ImGuiCol_HeaderActive].z, 1.0f);
        cs.controlAccent      = ImVec4(colors[ImGuiCol_HeaderActive].x, colors[ImGuiCol_HeaderActive].y, colors[ImGuiCol_HeaderActive].z, 1.0f);
        cs.transportBarBG     = colors[ImGuiCol_TitleBg];
        const bool useSoftTimecodeTheme = (theme == AppTheme::RoseCedar || theme == AppTheme::Ocean);
        auto mixVec4 = [](const ImVec4& a, const ImVec4& b, float t) {
            return ImVec4(
                a.x + (b.x - a.x) * t,
                a.y + (b.y - a.y) * t,
                a.z + (b.z - a.z) * t,
                a.w + (b.w - a.w) * t);
        };
        auto withThemeAlpha = [](ImVec4 c, float a) { c.w = a; return c; };
        cs.historyCapsuleBG   = withThemeAlpha(mixVec4(cs.toolbarBG, cs.mainWindowBG, 0.10f), 1.0f);
        cs.historyCapsuleActiveBG = withThemeAlpha(mixVec4(cs.frameBgBase, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.72f), 1.0f);
        cs.interfaceText      = colors[ImGuiCol_Text];
        if (useSoftTimecodeTheme) {
            cs.timecodeText      = withThemeAlpha(mixVec4(cs.interfaceText, COLOR_SELECTED, 0.28f), 0.98f);
            cs.timecodeTextHover = withThemeAlpha(mixVec4(cs.interfaceText, COLOR_ACCENT, 0.26f), 1.0f);
        } else {
            cs.timecodeText      = ImVec4(1.0f, 0.859f, 0.302f, 0.930f);  // #FFDB4D Amber — playback focus
            cs.timecodeTextHover = ImVec4(1.0f, 0.859f, 0.302f, 1.0f);   // #FFDB4D Amber hover
        }
        cs.resultsBG          = colors[ImGuiCol_ChildBg];
        cs.resultsHeaderBG    = colors[ImGuiCol_TableHeaderBg];
        cs.resultsText        = colors[ImGuiCol_Text];
        cs.resultsOutline     = cs.chromeBorder;
        cs.resultsSelection   = ImVec4(colors[ImGuiCol_HeaderActive].x, colors[ImGuiCol_HeaderActive].y, colors[ImGuiCol_HeaderActive].z, 1.0f);
        cs.resultsActiveBorder = (theme == AppTheme::RoseCedar)
            ? ImVec4(0.51f, 0.71f, 0.88f, 0.72f)  // ice blue border — duotone: rose row bg + blue indicator
            : ImVec4(0.78f, 0.62f, 0.22f, 0.85f); // warm gold for dark themes
        cs.resultsScrollbar   = ImVec4(colors[ImGuiCol_ScrollbarGrab].x, colors[ImGuiCol_ScrollbarGrab].y, colors[ImGuiCol_ScrollbarGrab].z, 1.0f);
        cs.resultsTabBG       = withThemeAlpha(colors[ImGuiCol_Tab], 0.96f);
        cs.resultsTabHover    = withThemeAlpha(colors[ImGuiCol_TabHovered], 1.0f);
        cs.resultsTabActive   = withThemeAlpha(colors[ImGuiCol_TabActive], 1.0f);
        cs.resultsSecondaryText = ImVec4(
            colors[ImGuiCol_TextDisabled].x * 0.85f + colors[ImGuiCol_Text].x * 0.15f,
            colors[ImGuiCol_TextDisabled].y * 0.85f + colors[ImGuiCol_Text].y * 0.15f,
            colors[ImGuiCol_TextDisabled].z * 0.85f + colors[ImGuiCol_Text].z * 0.15f, 1.0f);
        // Played file text: warm tint per stock theme
        if (theme == AppTheme::RoseCedar)
            cs.resultsPlayedText = ImVec4(0.678f, 0.329f, 0.439f, 1.0f);
        else if (theme == AppTheme::Ocean)
            cs.resultsPlayedText = ImVec4(0.95f, 0.65f, 0.75f, 1.0f);
        else
            cs.resultsPlayedText = ImVec4(0.95f, 0.80f, 0.52f, 1.0f);
        cs.playlistGradientStart = cs.resultsSelection;
        cs.playlistGradientEnd = withThemeAlpha(mixVec4(cs.resultsSelection, cs.resultsBG, 0.42f), 1.0f);
        cs.playlistGradientHighlight = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        cs.playlistGradientShadow = cs.resultsBG;
        cs.metadataPanelBG    = colors[ImGuiCol_ChildBg];
        cs.metadataPanelText  = colors[ImGuiCol_Text];
        cs.metadataPanelLabel = ImVec4(
            std::min(colors[ImGuiCol_TextDisabled].x * 1.3f, 1.0f),
            std::min(colors[ImGuiCol_TextDisabled].y * 1.3f, 1.0f),
            std::min(colors[ImGuiCol_TextDisabled].z * 1.3f, 1.0f), 1.0f);
        cs.metadataPanelScrollbar = ImVec4(colors[ImGuiCol_ScrollbarGrab].x, colors[ImGuiCol_ScrollbarGrab].y, colors[ImGuiCol_ScrollbarGrab].z, 1.0f);
        auto u32ToVec4 = [](ImU32 c) -> ImVec4 {
            return ImVec4(((c >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f, ((c >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f,
                          ((c >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f, ((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f);
        };
        cs.waveformBG         = u32ToVec4(g_waveformBgColor);
        cs.waveformPanelBorder = withThemeAlpha(mixVec4(cs.waveformBG, cs.chromeBorder, 0.58f), 1.0f);
        cs.waveformSplitterBG = withThemeAlpha(mixVec4(cs.resultsBG, cs.waveformBG, 0.18f), 1.0f);
        cs.waveformSplitterLine = withThemeAlpha(mixVec4(cs.waveformSplitterBG, cs.waveformPanelBorder, 0.32f), 1.0f);
        cs.waveformColor      = u32ToVec4(g_waveformColor);
        cs.miniWaveColor      = u32ToVec4(g_miniWaveColor);
        cs.miniWaveBG         = u32ToVec4(g_miniWaveBgColor);
        cs.waveformPositionLine = (theme == AppTheme::RoseCedar)
            ? ImVec4(132.0f / 255.0f, 74.0f / 255.0f, 102.0f / 255.0f, 1.0f)
            : ((theme == AppTheme::Ocean)
                ? ImVec4(54.0f / 255.0f, 47.0f / 255.0f, 50.0f / 255.0f, 1.0f)
                : ImVec4(1.0f, 200.0f / 255.0f, 50.0f / 255.0f, 1.0f));
        cs.waveformSecondaryColor = withThemeAlpha(mixVec4(cs.waveformColor, cs.waveformPositionLine, 0.30f), 1.0f);
        cs.filterBrowserBG    = colors[ImGuiCol_ChildBg];
        cs.filterBrowserText  = colors[ImGuiCol_Text];
        // Heading slightly muted from main text (works for both dark and light themes)
        cs.filterBrowserHeading = ImVec4(
            colors[ImGuiCol_Text].x * 0.7f + colors[ImGuiCol_TextDisabled].x * 0.3f,
            colors[ImGuiCol_Text].y * 0.7f + colors[ImGuiCol_TextDisabled].y * 0.3f,
            colors[ImGuiCol_Text].z * 0.7f + colors[ImGuiCol_TextDisabled].z * 0.3f, 1.0f);
        cs.filterBrowserOutline = cs.chromeBorder;
        cs.filterBrowserSelection = ImVec4(colors[ImGuiCol_HeaderActive].x, colors[ImGuiCol_HeaderActive].y, colors[ImGuiCol_HeaderActive].z, 1.0f);
        cs.filterBrowserScrollbar = ImVec4(colors[ImGuiCol_ScrollbarGrab].x, colors[ImGuiCol_ScrollbarGrab].y, colors[ImGuiCol_ScrollbarGrab].z, 1.0f);
        cs.filterBrowserSectionBG = withThemeAlpha(mixVec4(cs.filterBrowserBG, cs.filterBrowserSelection, 0.14f), 1.0f);
        cs.filterBrowserButtonBG = withThemeAlpha(mixVec4(colors[ImGuiCol_Button], cs.filterBrowserSelection, 0.10f), 1.0f);
        const bool sidebarSubpaneLightTheme = (cs.filterBrowserBG.x + cs.filterBrowserBG.y + cs.filterBrowserBG.z) > 2.15f;
        const ImVec4 sidebarSubpaneWarmWhite = ImVec4(0.988f, 0.978f, 0.952f, 1.0f);
        const float sidebarSubpaneLift = sidebarSubpaneLightTheme ? 0.09f : 0.055f;
        cs.sidebarSubpaneBG = withThemeAlpha(
            mixVec4(
                mixVec4(cs.filterBrowserBG, sidebarSubpaneWarmWhite, sidebarSubpaneLift),
                cs.mainWindowBG,
                0.05f),
            1.0f);
        cs.sidebarSubpaneDivider = withThemeAlpha(
            mixVec4(
                mixVec4(cs.filterBrowserOutline, cs.sidebarSubpaneBG, sidebarSubpaneLightTheme ? 0.58f : 0.34f),
                cs.filterBrowserSelection,
                sidebarSubpaneLightTheme ? 0.05f : 0.12f),
            sidebarSubpaneLightTheme ? 0.22f : 0.30f);
        cs.filterBrowserTreeText = withThemeAlpha(colors[ImGuiCol_Text], 1.0f);
        cs.filterBrowserTreeSelection = withThemeAlpha(colors[ImGuiCol_HeaderActive], 1.0f);
        cs.filterBrowserSearchHitText = withThemeAlpha(mixVec4(cs.controlAccent, cs.filterBrowserTreeText, 0.25f), 1.0f);
        cs.filterBrowserLocateTint = colors[ImGuiCol_ButtonActive];
        cs.tabBG              = colors[ImGuiCol_Tab];
        cs.transferButtonBG   = colors[ImGuiCol_ButtonActive];
        cs.searchButtonBG     = cs.resultsSelection;
        cs.volumeColor        = (theme == AppTheme::RoseCedar)
            ? ImVec4(0.55f, 0.30f, 0.42f, 1.0f)   // deep rose for light theme
            : ImVec4(0.196f, 0.784f, 0.314f, 1.0f); // standard green for dark themes
        cs.volumeClipColor    = ImVec4(1.0f, 0.2f, 0.2f, 1.0f);
        cs.transferHistoryBG  = colors[ImGuiCol_ChildBg];
        cs.transferHistoryText = colors[ImGuiCol_Text];
        cs.spottingBG         = colors[ImGuiCol_ChildBg];
        cs.spottingText       = colors[ImGuiCol_Text];
        cs.coverWallBG        = cs.metadataPanelBG;
        cs.menuPopupBG        = cs.popupBG;
        cs.dialogBG           = withThemeAlpha(mixVec4(cs.popupBG, cs.mainWindowBG, 0.08f), 0.98f);
        cs.dialogPanelBG      = withThemeAlpha(mixVec4(cs.dialogBG, cs.frameBgBase, 0.16f), 1.0f);
        cs.resultsGradientStart = cs.resultsBG;
        cs.resultsGradientEnd = withThemeAlpha(mixVec4(cs.resultsBG, cs.resultsSelection, 0.10f), 1.0f);
        cs.waveformFooterBG   = withThemeAlpha(mixVec4(cs.waveformBG, cs.mainWindowBG, 0.28f), 1.0f);
        cs.modeCapsuleBG      = withThemeAlpha(mixVec4(cs.toolbarBG, cs.mainWindowBG, 0.08f), 1.0f);
        cs.modeCapsuleActiveBG = cs.historyCapsuleActiveBG;
        cs.meterBg            = withThemeAlpha(mixVec4(cs.mainWindowBG, cs.frameBgBase, 0.30f), 1.0f);
        cs.meterBase          = ImVec4(0.40f, 0.72f, 0.45f, 1.0f);
        cs.meterMid           = ImVec4(0.55f, 0.78f, 0.50f, 1.0f);
        cs.meterWarning       = ImVec4(0.82f, 0.78f, 0.42f, 1.0f);
        cs.meterClip          = ImVec4(0.88f, 0.38f, 0.35f, 1.0f);
        cs.meterScaleText     = cs.resultsSecondaryText;
        cs.diagnosticOverlayBG = ImVec4(cs.dialogPanelBG.x, cs.dialogPanelBG.y, cs.dialogPanelBG.z, 0.92f);
        cs.diagnosticOverlayText = cs.interfaceText;
        cs.diagnosticOverlayAccent = cs.toolbarAccent;
        cs.diagnosticOverlayMutedText = withThemeAlpha(mixVec4(cs.interfaceText, cs.diagnosticOverlayBG, 0.42f), 1.0f);
        // Preset dial tokens — must be derived here since ApplySemanticThemeDefaults
        // only runs when themes are loaded through the ThemeEditor path; stock themes
        // (Dark/Ocean/RoseCedar) go through this sync block exclusively.
        cs.presetDialBg               = withThemeAlpha(mixVec4(cs.mainWindowBG, cs.toolbarBG, 0.22f), 1.0f);
        cs.presetDialCardActiveBg     = cs.modeCapsuleActiveBG;
        cs.presetDialCardActiveText   = cs.interfaceText;
        cs.presetDialCardInactiveText = cs.interfaceText;
        cs.presetDialAccent           = withThemeAlpha(mixVec4(cs.interfaceText, cs.modeCapsuleActiveBG, 0.30f), 1.0f);
    }

    // Sync legacy globals from ThemeColorScheme (single source of truth)
    SyncLegacyColorsFromTheme();

    static ImU32 s_lastAppliedWaveformBgColor = 0;
    static ImU32 s_lastAppliedMiniWaveColor = 0;
    static ImU32 s_lastAppliedMiniWaveBgColor = 0;
    if (g_waveformColor != g_lastAppliedWaveformColor || g_waveformBgColor != s_lastAppliedWaveformBgColor ||
        g_miniWaveColor != s_lastAppliedMiniWaveColor || g_miniWaveBgColor != s_lastAppliedMiniWaveBgColor) {
        g_lastAppliedWaveformColor = g_waveformColor;
        s_lastAppliedWaveformBgColor = g_waveformBgColor;
        s_lastAppliedMiniWaveColor = g_miniWaveColor;
        s_lastAppliedMiniWaveBgColor = g_miniWaveBgColor;
        // 释放所有旧纹理
        for (auto& [path, tex] : g_miniWaveTextureCache) {
            if (tex.hasTexture && tex.textureId) {
                DeleteMiniWaveTexture(tex.textureId);
            }
        }
        g_miniWaveTextureCache.clear();
    }
}

// Apply custom colors on top of theme
void ApplyCustomColors(const AppSettings& settings) {
    if (!settings.useCustomColors) return;

    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* colors = style.Colors;

    // Apply custom background
    colors[ImGuiCol_WindowBg] = settings.customBgColor;
    colors[ImGuiCol_ChildBg] = ImVec4(
        settings.customBgColor.x + 0.03f,
        settings.customBgColor.y + 0.03f,
        settings.customBgColor.z + 0.03f, 1.0f);

    // Apply custom text color
    colors[ImGuiCol_Text] = settings.customTextColor;
    colors[ImGuiCol_TextDisabled] = ImVec4(
        settings.customTextColor.x * 0.6f,
        settings.customTextColor.y * 0.6f,
        settings.customTextColor.z * 0.6f, 1.0f);

    // Apply custom accent color
    colors[ImGuiCol_HeaderActive] = settings.customAccentColor;
    colors[ImGuiCol_ButtonActive] = settings.customAccentColor;
    colors[ImGuiCol_TabActive] = settings.customAccentColor;
    colors[ImGuiCol_SliderGrab] = settings.customAccentColor;
    colors[ImGuiCol_SliderGrabActive] = ImVec4(
        settings.customAccentColor.x * 1.2f,
        settings.customAccentColor.y * 1.2f,
        settings.customAccentColor.z * 1.2f, 1.0f);

    // Apply custom waveform color
    g_waveformColor = IM_COL32(
        (int)(settings.customWaveformColor.x * 255),
        (int)(settings.customWaveformColor.y * 255),
        (int)(settings.customWaveformColor.z * 255), 255);
    g_waveformRmsColor = IM_COL32(
        (int)(settings.customWaveformColor.x * 200),
        (int)(settings.customWaveformColor.y * 200),
        (int)(settings.customWaveformColor.z * 200), 160);

    ThemeColors::applySimpleCustomOverrides(
        ThemeColors::current(),
        settings.customBgColor,
        settings.customTextColor,
        settings.customAccentColor,
        settings.customWaveformColor,
        settings.customVolumeColor);
    SyncLegacyColorsFromTheme();
}

// The one visual-theme entry every host calls.
//
// Windows WinMain and the macOS host must never choose colors themselves: they
// hand the already-loaded settings to this function, which resolves the theme
// the settings ask for (stock preset / user theme file / custom colors over a
// stock preset) through ThemeColors, then applies the interface scale on top.
// Every color a surface paints comes from that resolved scheme, so this stays
// the only place that writes ImGui's style colors or the waveform globals.
void ApplyThemeForSettings(const AppState& state, float scale) {
    const bool customThemeSelected =
        state.settings.theme == AppTheme::Custom && !state.settings.customThemeName.empty();
    const std::string settingsFileUtf8 =
        g_appSettingsPathUtf8.empty()
            ? Platform::HarkenUserData::JoinExeFileUtf8(GetExeDirUtf8(), "settings.ini")
            : g_appSettingsPathUtf8;
    bool appliedVisualTheme = false;

    if (harken::theme_schedule::Ready() && state.settings.theme == AppTheme::Custom &&
        ThemeColors::customized()) {
        ThemeColors::applyToImGui();
        appliedVisualTheme = true;
    } else if (state.settings.theme == AppTheme::Custom && !state.settings.customThemeName.empty()) {
        if (!ThemeColors::customized()) {
            try {
                const std::filesystem::path settingsFile = std::filesystem::u8path(settingsFileUtf8);
                const std::filesystem::path customPath =
                    harken::theme_library::CustomThemePath(settingsFile);
                const std::filesystem::path legacyPath = std::filesystem::u8path(
                    Platform::HarkenUserData::JoinExeFileUtf8(GetExeDirUtf8(), "theme_custom.json"));
                std::string adoptError;
                harken::theme_library::AdoptLegacyCustomTheme(legacyPath, customPath, adoptError);
                appliedVisualTheme = ThemeColors::loadAndApplyThemeFile(customPath.u8string());
            } catch (...) {}
        }
        if (!appliedVisualTheme && ThemeColors::customized()) {
            ThemeColors::applyToImGui();
            appliedVisualTheme = true;
        }
        if (!appliedVisualTheme) {
            ApplyTheme(AppTheme::Dark);
            appliedVisualTheme = true;
        }
    } else {
        if (!state.showThemeEditor) {
            ThemeColors::deactivateCustomTheme();
        }
        ApplyTheme(state.settings.theme);
        appliedVisualTheme = true;
        if (state.settings.useCustomColors) {
            ApplyCustomColors(state.settings);
        }
        if (!state.settings.useCustomColors &&
            ThemeColors::shouldApplyCurrentScheme(state.showThemeEditor, customThemeSelected)) {
            ThemeColors::applyToImGui();
        }
    }
    if (!appliedVisualTheme &&
        ThemeColors::shouldApplyCurrentScheme(state.showThemeEditor, customThemeSelected)) {
        ThemeColors::applyToImGui();
    }
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    ThemeColors::discardPendingUiChromeResync();
}
