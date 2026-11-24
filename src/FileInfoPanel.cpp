#include "FileInfoPanel.h"

#include "AppState.h"
#include "Localization.h"
#include "ThemeInspector.h"
#include <cmath>
#include "Theme.h"
#include "TransientScrollbarHost.h"
#include "ui/CoreWorkspaceStyle.h"
#include "ui/TransportContrast.h"
#include "ui/UiScale.h"

#include "imgui.h"

#ifdef _WIN32
void RenderPerformanceMonitorContent(AppState& state);
#endif

FileInfoPanelChrome MakeFileInfoPanelChrome() {
    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* themeColors = style.Colors;
    auto withAlpha = [](ImVec4 c, float a) -> ImVec4 { c.w = a; return c; };
    auto mix = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };

    const auto& infoTheme = ThemeColors::current();
    const ImVec4 kAccent = withAlpha(ThemeColors::infoPanelAccent(infoTheme), 1.0f);
    const ImVec4 kSelected = withAlpha(COLOR_SELECTED, 1.0f);
    const ImVec4 kPanelBase = themeColors[ImGuiCol_ChildBg];
    FileInfoPanelChrome chrome;
    chrome.kAccent = kAccent;
    chrome.kSelected = kSelected;
    chrome.kPanelBase = kPanelBase;
    chrome.kShellSurface = withAlpha(mix(kPanelBase, themeColors[ImGuiCol_WindowBg], 0.18f), 0.98f);
    chrome.kShellSectionBg = withAlpha(mix(chrome.kShellSurface, kAccent, 0.08f), 0.96f);
    chrome.kShellSectionBgStrong = withAlpha(mix(chrome.kShellSurface, kAccent, 0.14f), 0.98f);
    chrome.kShellSectionEdge = withAlpha(mix(ThemeColors::infoPanelDockEdge(infoTheme), kAccent, 0.16f), 1.0f);
    chrome.kShellSectionAccent = withAlpha(mix(kAccent, kSelected, 0.16f), 1.0f);
    chrome.kPanelTab = withAlpha(mix(kPanelBase, kAccent, 0.10f), 0.82f);
    chrome.kPanelTabHover = withAlpha(mix(kPanelBase, kAccent, 0.20f), 0.90f);
    chrome.kPanelTabActive = withAlpha(mix(kPanelBase, kAccent, 0.28f), 0.96f);
    chrome.kPanelTabUnfocused = withAlpha(mix(kPanelBase, themeColors[ImGuiCol_TabUnfocused], 0.46f), 0.84f);
    chrome.kPanelTabUnfocusedActive = withAlpha(mix(kPanelBase, themeColors[ImGuiCol_TabUnfocusedActive], 0.50f), 0.88f);
    chrome.kMutedButton = withAlpha(mix(kPanelBase, themeColors[ImGuiCol_Button], 0.55f), 1.0f);
    chrome.kPathChipBase = withAlpha(mix(kPanelBase, COLOR_ACCENT, 0.35f), 0.86f);
    chrome.kPathChipHover = withAlpha(mix(themeColors[ImGuiCol_ButtonHovered], COLOR_ACCENT, 0.55f), 1.0f);
    chrome.kPathChipActive = withAlpha(mix(themeColors[ImGuiCol_ButtonActive], COLOR_SELECTED, 0.45f), 1.0f);
    chrome.kPathChipText = withAlpha(mix(themeColors[ImGuiCol_Text], COLOR_ACCENT, 0.35f), 1.0f);
    chrome.kCurrentItemText = withAlpha(mix(themeColors[ImGuiCol_Text], COLOR_ACCENT, 0.45f), 1.0f);
    chrome.kInfoLabelText = withAlpha(mix(kAccent, themeColors[ImGuiCol_Text], 0.20f), 0.99f);
    chrome.kInfoMutedText = withAlpha(mix(themeColors[ImGuiCol_TextDisabled], themeColors[ImGuiCol_Text], 0.28f), 1.0f);
    return chrome;
}

void DecorateFileInfoTab(const FileInfoPanelChrome& chrome, bool selected) {
    auto withAlpha = [](ImVec4 c, float a) -> ImVec4 { c.w = a; return c; };
    auto mix = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 mn = ImGui::GetItemRectMin();
    ImVec2 mx = ImGui::GetItemRectMax();
    if (mx.x <= mn.x || mx.y <= mn.y) return;
    const ImVec4 cue = withAlpha(mix(chrome.kAccent, chrome.kSelected, 0.18f), 1.0f);
    const bool isLightInfoTabTheme =
        (chrome.kPanelTab.x + chrome.kPanelTab.y + chrome.kPanelTab.z) > 2.10f;
    const bool hovered = ImGui::IsItemHovered();
    const float fillAlpha = selected ? 0.14f : (hovered ? 0.07f : 0.0f);
    if (fillAlpha > 0.0f) {
        dl->AddRectFilled(
            mn, mx,
            ImGui::GetColorU32(withAlpha(cue, fillAlpha)),
            4.0f);
    }
    // F-044 /typeset: light-theme active emphasis was too faint vs
    // dark (0.14/0.24 vs 0.30/0.72). Bump the light side so the
    // active tab is clearly the selected one on RoseCedar/JadeMist.
    if (selected || hovered) {
        dl->AddRect(
            ImVec2(mn.x + 0.5f, mn.y + 0.5f),
            ImVec2(mx.x - 0.5f, mx.y - 0.5f),
            ImGui::GetColorU32(withAlpha(cue, selected ? (isLightInfoTabTheme ? 0.26f : 0.30f) : (isLightInfoTabTheme ? 0.10f : 0.12f))),
            4.0f, 0, 1.0f);
    }
    if (selected) {
        dl->AddLine(
            ImVec2(mn.x + 6.0f, mx.y - 1.0f),
            ImVec2(mx.x - 6.0f, mx.y - 1.0f),
            ImGui::GetColorU32(withAlpha(cue, isLightInfoTabTheme ? 0.48f : 0.72f)),
            2.0f);
    } else if (hovered) {
        dl->AddLine(
            ImVec2(mn.x + 8.0f, mx.y - 1.0f),
            ImVec2(mx.x - 8.0f, mx.y - 1.0f),
            ImGui::GetColorU32(withAlpha(cue, isLightInfoTabTheme ? 0.18f : 0.24f)),
            1.0f);
    }
}

void RenderFileInfoFieldVisibilityMenu(AppState& state) {
    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(1) && !ImGui::IsAnyItemHovered()) {
        ImGui::OpenPopup("##FileInfoVisibilityMenu");
    }
    if (BeginTransientScrollbarPopup("##FileInfoVisibilityMenu")) {
        ImGui::TextDisabled("%s", L(Info_ShowHideFields));
    ImGui::Separator();
        ImGui::MenuItem(L(Info_AudioType), nullptr, &state.settings.infoShowAudioType);
        ImGui::MenuItem(L(Info_BitDepth), nullptr, &state.settings.infoShowBitDepth);
        ImGui::MenuItem(L(Info_Channels), nullptr, &state.settings.infoShowChannels);
        ImGui::MenuItem(L(Info_SampleRate), nullptr, &state.settings.infoShowSampleRate);
        ImGui::MenuItem(L(Info_TotalFrames), nullptr, &state.settings.infoShowTotalFrames);
        ImGui::MenuItem(L(Info_Duration), nullptr, &state.settings.infoShowDuration);
        ImGui::Separator();
        ImGui::MenuItem(L(Info_FileName), nullptr, &state.settings.infoShowFilename);
        ImGui::MenuItem(L(Info_Path), nullptr, &state.settings.infoShowPath);
        ImGui::Separator();
        ImGui::MenuItem(L(Info_CreateDate), nullptr, &state.settings.infoShowCreateDate);
        ImGui::MenuItem(L(Info_ModifyDate), nullptr, &state.settings.infoShowModifyDate);
        ImGui::MenuItem(L(Info_EntryDate), nullptr, &state.settings.infoShowEntryDate);
        ImGui::MenuItem(L(Info_ScanDate), nullptr, &state.settings.infoShowScannedDate);
        ImGui::Separator();
        ImGui::MenuItem(L(Info_Description), nullptr, &state.settings.infoShowDescription);
        ImGui::MenuItem(L(Info_Keywords), nullptr, &state.settings.infoShowKeywords);
        ImGui::MenuItem(L(Info_Category), nullptr, &state.settings.infoShowCategory);
        ImGui::MenuItem(L(Info_BWFields), nullptr, &state.settings.infoShowBWFields);
        ImGui::MenuItem(L(Info_Rating), nullptr, &state.settings.infoShowRating);
        ImGui::MenuItem(L(Info_Cover), nullptr, &state.settings.infoShowCover);
        ImGui::EndPopup();
    }
}

int PushFileInfoShellStyle(const ThemeColorScheme& tcs) {
    const ImVec4 infoPanelBg = ThemeColors::infoPanelDockBG(tcs);
    const ImVec4 infoPanelBorder = ThemeColors::infoPanelDockEdge(tcs);
    const ImVec4 infoScrollbar = ThemeColors::fileInfoPanelScrollbar(tcs);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,             infoPanelBg);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,              infoPanelBg);
    ImGui::PushStyleColor(ImGuiCol_Text,                 tcs.metadataPanelText);
    const ImVec4 muted = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ThemeColors::customized() ? muted :
        TransportContrast::ForSurface(muted, infoPanelBg, 6.0));
    ImGui::PushStyleColor(ImGuiCol_Border,               infoPanelBorder);
    aura::ui::workspace::PushTransientScrollbarColors(
        ImVec4(infoScrollbar.x, infoScrollbar.y, infoScrollbar.z, 0.40f),
        ImVec4(infoScrollbar.x, infoScrollbar.y, infoScrollbar.z, 0.60f),
        ImVec4(infoScrollbar.x, infoScrollbar.y, infoScrollbar.z, 0.80f));
    return 9;
}


namespace {
constexpr bool kDiagnostics = AURA_BUILD_DIAGNOSTICS != 0;
constexpr float kPageButtonWidth = 24.0f;
constexpr int kVisibilityAction = 5;
constexpr int kSimilarSoundsAction = 6;

struct PageActionLayout {
    float scale;
    float buttonWidth;
    float width;
    bool compact;
    bool similarInMenu;
};

PageActionLayout MeasurePageActions(AppState& state, float availableWidth, bool grouped) {
    auto& pages = state.settings.infoPages;
    pages.Normalize(kDiagnostics);
    const float scale = aura::ui::dpi::UiScale();
    const int visibleCount = pages.VisibleCount(kDiagnostics);
    const float buttonWidth = kPageButtonWidth * scale;
    const int expandedCount = visibleCount + 1 + (pages.similarSoundsVisible ? 1 : 0);
    const float expandedWidth = expandedCount * buttonWidth + 6.0f * scale;
    const bool compact = availableWidth < 172.0f * scale || availableWidth < expandedWidth;
    const bool similarInMenu = compact && grouped;
    const bool showSimilar = pages.similarSoundsVisible && !similarInMenu;
    const int count = (compact ? 1 : visibleCount) + 1 + (showSimilar ? 1 : 0);
    return {scale, buttonWidth, count * buttonWidth + 6.0f * scale, compact, similarInMenu};
}

const char* PageLabel(int page) {
    switch (page) {
    case 0: return L(Info_MetaSummaryTab);
    case 1: return L(Info_ArtworkTab);
    case 2: return L(Info_TransferHistoryTab);
    case 3: return L(Info_PlayHistoryTab);
    default: return L(PerfMonitor_Title);
    }
}
const char* PageId(int page) {
    static const char* ids[] = {"info.metadataSummary", "info.artwork", "info.transferHistory", "info.playHistory", "info.performance"};
    return ids[page];
}
void DrawPageIcon(ImDrawList* dl, ImVec2 origin, int page, ImU32 color, float scale) {
    const float unit = .75f * scale;
    const float stroke = 1.3f * scale;
    auto point = [&](float offsetX, float offsetY) {
        return ImVec2(origin.x + offsetX * unit, origin.y + offsetY * unit);
    };
    auto line = [&](float fromX, float fromY, float toX, float toY) {
        dl->AddLine(point(fromX, fromY), point(toX, toY), color, stroke);
    };
    if (page == 0) {
        line(14,3,5,3); line(5,3,5,21); line(5,21,19,21); line(19,21,19,8);
        line(19,8,14,3); line(14,3,14,8); line(14,8,19,8);
        line(8,12,16,12); line(8,16,14,16);
    } else if (page == 1) {
        dl->AddRect(point(3, 3), point(21, 21), color, 1.5f * scale, 0, stroke);
        dl->AddCircle(point(8.5f, 8.5f), 1.1f * scale, color, 8, 1.1f * scale);
        line(4,17,10,12); line(10,12,14,16); line(14,16,17,13); line(17,13,21,17);
    } else if (page == 2) {
        line(4,6,20,6); line(20,6,16,2); line(20,6,16,10);
        line(8,14,20,14); line(8,19,17,19);
        dl->AddCircleFilled(point(4, 14), .8f * scale, color);
        dl->AddCircleFilled(point(4, 19), .8f * scale, color);
    } else if (page == 3) {
        dl->PathArcTo(point(12, 12), 6.75f * scale, 3.66519f, 8.90118f, 22);
        dl->PathStroke(color, 0, stroke);
        line(4,2,4,8); line(4,8,10,8);
        line(10,8,16,12); line(16,12,10,16); line(10,16,10,8);
    } else if (page == 4) {
        dl->AddRect(point(3, 4), point(21, 20), color, 1.5f * scale, 0, stroke);
        line(5,14,8,14); line(8,14,10,8); line(10,8,13,17); line(13,17,15,11); line(15,11,19,11);
    } else if (page == kSimilarSoundsAction) {
        const ImVec2 points[] = {
            point(4.32f, 12), point(7.68f, 6.72f), point(11.28f, 18.72f),
            point(14.88f, 4.32f), point(18.72f, 13.92f)
        };
        dl->AddPolyline(points, IM_ARRAYSIZE(points), color, ImDrawFlags_None, stroke);
    } else {
        for (float offsetX : {5.0f, 12.0f, 19.0f}) dl->AddCircleFilled(point(offsetX, 12), scale, color);
    }
}
}

float FileInfoPageActionsWidth(AppState& state, float availableWidth, bool grouped) {
    return MeasurePageActions(state, availableWidth, grouped).width;
}

bool RenderFileInfoPageActions(AppState& state, ImVec2 position, float height, float availableWidth, bool grouped) {
    auto& pages = state.settings.infoPages;
    const auto layout = MeasurePageActions(state, availableWidth, grouped);
    const float scale = layout.scale;
    const bool compact = layout.compact;
    const bool similarInMenu = layout.similarInMenu;
    const ImVec2 saved = ImGui::GetCursorPos();
    const auto& theme = ThemeColors::current();
    const ImVec4 base = theme.metadataPanelText;
    const ImVec4 accent = ThemeColors::infoPanelAccent(theme);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = position.x;
    ImGui::PushID("InfoPageActions");
    auto button = [&](int page, bool selected) {
        ImGui::SetCursorPos(ImVec2(x, position.y));
        ImGui::PushID(page);
        const bool clicked = ImGui::InvisibleButton("page", ImVec2(layout.buttonWidth, height));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 topLeft = ImGui::GetItemRectMin();
        const ImVec4 color = selected || hovered ? base : ImVec4(base.x,base.y,base.z,base.w*.72f);
        DrawPageIcon(dl, ImVec2(topLeft.x + 3.0f * scale, topLeft.y + (height - 18.0f * scale) * .5f),
                     page, ImGui::GetColorU32(color), scale);
        if (selected) {
            const float underlineY = topLeft.y + height - 2.0f * scale;
            dl->AddLine(ImVec2(topLeft.x + 4.0f * scale, underlineY),
                        ImVec2(topLeft.x + 20.0f * scale, underlineY), ImGui::GetColorU32(accent), 2.0f * scale);
        }
        const bool similar = page == kSimilarSoundsAction;
        const char* label = similar ? L(Similar_OpenTooltip) : (page < 5 ? PageLabel(page) : L(Info_VisiblePages));
        const char* id = similar ? "info.similarSounds" : (page < 5 ? PageId(page) : "info.pageVisibility");
        ThemeInspector::RegisterLastItem(id, label, "src/FileInfoPanel.cpp");
        if (hovered) ImGui::SetTooltip("%s", label);
        ImGui::PopID();
        x += layout.buttonWidth;
        return clicked;
    };
    bool similarClicked = pages.similarSoundsVisible && !similarInMenu && button(kSimilarSoundsAction, false);
    for (int i=0; i<5; ++i) {
        if (!pages.IsVisible(static_cast<InfoPage>(i), kDiagnostics) || (compact && pages.selected != i)) continue;
        if (button(i, pages.selected == i) && pages.Select(static_cast<InfoPage>(i),kDiagnostics)) state.settingsDirty = true;
    }
    if (button(kVisibilityAction,false)) ImGui::OpenPopup("visibility");
    if (BeginTransientScrollbarPopup("visibility")) {
        if (compact) {
            if (similarInMenu && pages.similarSoundsVisible) {
                similarClicked = ImGui::MenuItem(L(Similar_OpenTooltip));
                ThemeInspector::RegisterLastItem("info.similarSounds", L(Similar_OpenTooltip), "src/FileInfoPanel.cpp");
            }
            for (int i=0; i<5; ++i) {
                if (!pages.IsVisible(static_cast<InfoPage>(i),kDiagnostics)) continue;
                ImGui::PushID(i);
                if (ImGui::MenuItem(PageLabel(i), nullptr, pages.selected==i)) {
                    if (pages.Select(static_cast<InfoPage>(i),kDiagnostics)) state.settingsDirty = true;
                }
                ThemeInspector::RegisterLastItem((std::string("info.select.")+std::to_string(i)).c_str(),PageLabel(i),"src/FileInfoPanel.cpp");
                ImGui::PopID();
            }
            ImGui::Separator();
        }
        ImGui::TextDisabled("%s", L(Info_VisiblePages));
        if (ImGui::MenuItem(L(Similar_Title), nullptr, &pages.similarSoundsVisible)) state.settingsDirty = true;
        ThemeInspector::RegisterLastItem("info.visibility.similarSounds", L(Similar_Title), "src/FileInfoPanel.cpp");
        for (int i=0; i<5; ++i) {
            const auto page = static_cast<InfoPage>(i);
            if (!InfoPageNavigation::Available(page,kDiagnostics)) continue;
            const bool visible = pages.IsVisible(page,kDiagnostics);
            const bool enabled = !visible || pages.VisibleCount(kDiagnostics)>1;
            ImGui::PushID(i+10);
            if (ImGui::MenuItem(PageLabel(i),nullptr,visible,enabled)) {
                if (pages.SetVisible(page,!visible,kDiagnostics)) state.settingsDirty = true;
            }
            ThemeInspector::RegisterLastItem((std::string("info.visibility.")+std::to_string(i)).c_str(),PageLabel(i),"src/FileInfoPanel.cpp");
            if (!enabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",L(Info_KeepOnePage));
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    ImGui::SetCursorPos(saved);
    return similarClicked;
}

void RenderFileInfoPanelContent(AppState& state, float panelWidth) {
    GuardInfoMetadataContext(state);
    auto& pages = state.settings.infoPages;
    pages.Normalize(kDiagnostics);
    if (state.switchToCoverTabAfterRebuild) {
        // A background rebuild must not restore an explicitly hidden entry.
        if (!state.infoEditSession.active && pages.Select(InfoPage::Artwork,kDiagnostics)) state.settingsDirty = true;
        state.switchToCoverTabAfterRebuild = false;
    }
    #ifdef _WIN32
    if (pages.selected == static_cast<int>(InfoPage::Performance)) {
        RenderPerformanceMonitorContent(state);
        return;
    }
    #endif
    const FileInfoPanelChrome chrome = MakeFileInfoPanelChrome();
    RenderFileInfoFieldVisibilityMenu(state);
    RenderFileInfoPanelTabContents(state, panelWidth, chrome);
}
