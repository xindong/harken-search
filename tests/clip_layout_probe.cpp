// Headless, built by test_clip_controls_in_real_imgui_frames. Generated includes
// come from main.cpp. Measure ImGui items, not a second implementation of layout.
#include "FolderTreeControls.h"
#include "Localization.h"
#include "ThemeModuleColors.h"
#include "ui/ToolbarSearchControls.h"
#include <functional>
#include "SearchCommands.h"
#include "ui/ActionButtonStyle.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "helpers.inc"

// The probe links the actual widgets, with inert theme/tooltip callbacks.
ThemeColorScheme& ThemeColors::current() { static ThemeColorScheme theme{}; return theme; }
ThemeModuleColors ResolveThemeModuleColors(const ThemeColorScheme&) { return {}; }

namespace {
ImGuiID observedInputId;
float visibleEditorWidth;
}

// Measure the input item itself, not the outer search field or its icons.
void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData*) {
    if (id != observedInputId || ctx->ActiveId != id)
        return;
    const auto& clip = ctx->CurrentWindow->ClipRect;
    const float padding = ctx->Style.FramePadding.x;
    visibleEditorWidth = ImMin(bb.Max.x - padding, clip.Max.x) - ImMax(bb.Min.x + padding, clip.Min.x);
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID, const char*, ImGuiItemStatusFlags) {}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

namespace {
int width, zoom;
void Check(bool ok, const char* label) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s (language=%d scale=%d width=%d)\n",
                     label, int(g_currentLanguage), zoom, width);
        std::exit(1);
    }
}

std::vector<ImRect> controls;
void Item(const char* label, float minWidth = 0) {
    const ImRect rect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    Check(rect.GetWidth() >= minWidth && rect.GetHeight() > 0 &&
          ImGui::GetCurrentWindow()->ClipRect.Contains(rect), label);
    for (const auto& previous : controls)
        Check(!rect.Overlaps(previous), label);
    controls.push_back(rect);
}

void Button(const char* label, bool small = false) {
    if (small) aura::ui::TextInk::SmallButton(label);
    else aura::ui::ActionButtonStyle::Draw(label, {});
    Item(label, aura::ui::FittedActionButtonSize(label).x);
    Check(controls.back().GetHeight() >= ImGui::CalcTextSize(label, nullptr, true).y, label);
}

void Model() {
    struct { std::string aiModelName = "base"; } state;
    const bool downloading = false, selectedModelExists = false, selectedModelLoaded = false;
    const ImVec4 aiInfoColor(1,1,1,1), aiOkColor = aiInfoColor, aiWarnColor = aiInfoColor;
    const char* modelItems[] = {GetAIModelSizeLabel(state.aiModelName)};
    int modelIdx = 0;
    #include "model.inc"
    Item("model", ImGui::GetFrameHeight());
    #include "download.inc"
    Button(modelButtonLabel);
    #include "directory.inc"
    Button(L(AI_ModelDirLink), true);
}

void Shortcuts() {
    #include "shortcut_hint.inc"
    Item("shortcut hint");
    {
        #include "shortcut_row.inc"
        for (const char* name : presetNames)
            Check(comboWidth >= aura::ui::FittedActionButtonSize(name).x + ImGui::GetFrameHeight(),
                  "preset preview text under arrow");
        Item("preset + label", comboWidth + labelWidth);
        #include "restore.inc"
        Button(L(Main_RestorePresetBtn));
    }
}

bool DrawRow(int requested, bool shortcuts) {
    width = requested;
    controls.clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(15, 20));
    if (shortcuts) {
        #include "shortcut_size.inc"
    }
    ImGui::SetNextWindowSize(ImVec2(float(width), 520));
    ImGui::Begin(shortcuts ? "Keys" : "AI");
    Check(ImGui::GetFontBaked()->FindGlyphNoFallback(0x952e) &&
          ImGui::GetFontBaked()->FindGlyphNoFallback(0x30ad), "Chinese and Japanese glyphs");
    if (shortcuts) Shortcuts(); else Model();
    ImGui::End();
    ImGui::Render();
    return controls.front().Max.y > controls.back().Min.y;
}

// Find the actual one-point transition. No threshold computed from the formula under test.
void WrapBoundary(bool shortcuts) {
    int narrow = shortcuts ? 540 : 560, wide = 2480;
    const bool compact = DrawRow(narrow, shortcuts);
    if (zoom == 200 && !shortcuts) Check(!compact, "high zoom must wrap model actions");
    if (shortcuts && g_currentLanguage == AppLanguage::Chinese && zoom == 100)
        Check(!compact, "Chinese hint must not share a crowded default row");
    Check(DrawRow(wide, shortcuts), "wide row should stay compact");
    if (compact) {
        // The normal model dialog can already fit all controls. Narrow it to
        // find its first wrap, without bypassing the shortcuts minimum size.
        wide = narrow;
        narrow = 350;
        Check(!DrawRow(narrow, shortcuts), "expected a wrapped row before the boundary");
    }
    while (wide - narrow > 1) {
        const int middle = (wide + narrow) / 2;
        if (DrawRow(middle, shortcuts)) wide = middle; else narrow = middle;
    }
    Check(!DrawRow(narrow, shortcuts) && DrawRow(wide, shortcuts), "one-point wrap boundary");
    std::printf("%s %d%% lang=%d wraps at %d, fits at %d\n",
                shortcuts ? "keys" : "model", zoom, int(g_currentLanguage), narrow, wide);
}

// Always request help, so the production popup guard is the only thing
// preventing the tooltip from drawing on top of the command list.
bool HoveredForHelp() { return true; }
namespace HarkenSearch { bool BeginTooltip() { return true; } }
bool ShowHelp(const char* kCmdMenuPopupId) {
    #include "help.inc"
    return false;
}

int columns;
bool measured;
float previousRight;
ImRect popup;
void CheckColumn(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* value) {
    dl->AddText(pos, color, value);
    if (!measured) return;
    const auto ink = aura::ui::TextInk::Measure(value, value + std::strlen(value));
    const ImRect text(pos.x + ink.minX, pos.y + ink.minY, pos.x + ink.maxX, pos.y + ink.maxY);
    const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    Check(ink.visible && row.Contains(text) && ImGui::GetCurrentWindow()->ClipRect.Contains(text), value);
    if (columns % 3) Check(text.Min.x >= previousRight, value);
    previousRight = text.Max.x;
    ++columns;
}

bool BeginTransientScrollbarPopup(const char* id, ImGuiWindowFlags flags) {
    if (!ImGui::BeginPopup(id, flags)) return false;
    if (measured) {
        const auto* v = ImGui::GetWindowViewport();
        popup = ImGui::GetCurrentWindow()->Rect();
        Check(ImRect(v->WorkPos.x, v->WorkPos.y, v->WorkPos.x + v->WorkSize.x,
                     v->WorkPos.y + v->WorkSize.y).Contains(popup), "popup off screen");
    }
    return true;
}

void SidebarItem(int i, int priorVertices = -1) {
    if (i == 0) {
        const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
        Check(vertices.Size > priorVertices, "folder search did not draw");
        const ImU32 outline = ImGui::GetColorU32(ThemeColors::current().searchFieldOutline);
        bool hasOutline = false;
        for (int v = priorVertices; v < vertices.Size; ++v)
            hasOutline |= vertices[v].col == outline;
        Check(hasOutline == (ThemeColors::current().searchFieldOutline.w > 0.001f),
              "folder search outline must follow the theme");
    }
    Item(i == 0 ? "folder search clipped" : i == 1 ? "folder refresh clipped" : "folder locate clipped", 1);
    Check(i == 0 || controls.back().GetWidth() == aura::folder_tree::controls::kButtonSize,
          "folder action did not render at full size");
}

struct AppState;
namespace HarkenSearch { void SetTooltip(const char*, ...) {} }
#include "folder_toolbar.inc"

void FolderToolbar(bool browser) {
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1180, 650);
    std::vector<int> widths;
    for (int available = 40; available <= 80; ++available)
        widths.push_back(available);
    widths.insert(widths.end(), {120, 140, 200});
    const char* searchId = browser ? "##BrowserFolderSearch" : "##FolderSearch";
    const char* refreshId = browser ? "##BrowserSidebarRefreshBtn" : "##SidebarRefreshBtn";
    const char* locateId = browser ? "##BrowserLocateCurrentFolderBtn" : "##LocateBtn";
    float minEditorWidth = 200.0f;
    for (int available : widths) {
        width = available;
        const std::string windowName = std::string("Folder###") + searchId + "_" + std::to_string(available);
        char search[32]{};
        int refresh = 0, locate = 0, escapes = 0;
        bool clearedBeforeCallback = false;
        ImVec2 otherControl;
        aura::folder_tree::controls::RefreshMotion motion;
        const auto draw = [&] {
            controls.clear();
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(40, 40));
            ImGui::SetNextWindowSize(ImVec2(float(available), 260));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::Begin(windowName.c_str(), nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
            Check(ImGui::GetCurrentWindow()->ClipRect.Max.x - ImGui::GetCursorScreenPos().x == available,
                  "folder probe width");
            ImGui::PushID(searchId);
            observedInputId = ImGui::GetID("##in");
            ImGui::PopID();
            ImGui::GetCurrentContext()->TestEngineHookItems = true;
            visibleEditorWidth = 0.0f;
            RenderFolderTreeExplorerToolbar(searchId, "Search folders", search, sizeof(search),
                refreshId, false, locateId, true, motion,
                [&] {
                    ++escapes;
                    clearedBeforeCallback = search[0] == '\0';
                    // The browser also clears its buffer in the callback; the database does not.
                    if (browser) search[0] = '\0';
                }, [&] { ++refresh; }, [&] { ++locate; }, "Locate", nullptr);
            ImGui::GetCurrentContext()->TestEngineHookItems = false;
            Check(controls.size() == 3, "folder toolbar must draw all three controls");
            ImGui::Button("Other", ImVec2(float(available), 24));
            const auto otherMin = ImGui::GetItemRectMin();
            otherControl = ImVec2(otherMin.x + available * 0.5f, otherMin.y + 12);
            ImGui::End();
            ImGui::PopStyleVar(3);
            ImGui::Render();
        };
        ThemeColors::current().searchFieldOutline = ImVec4(1, 0, 1, 0);
        draw();
        ThemeColors::current().searchFieldOutline.w = 1.0f;
        draw();
        const auto click = [&](ImVec2 pos) {
            io.AddMousePosEvent(pos.x, pos.y);
            draw();
            io.AddMouseButtonEvent(0, true);
            draw();
            io.AddMouseButtonEvent(0, false);
            draw();
        };
        click(controls[1].GetCenter());
        click(controls[2].GetCenter());
        Check(refresh == 1 && locate == 1, "folder actions did not respond to clicks");
        const auto rect = controls[0];
        const ImVec2 edit(rect.Min.x + (available < 80 ? rect.GetWidth() * 0.5f : 32.0f), rect.GetCenter().y);
        click(edit);
        io.AddInputCharactersUTF8("q");
        draw();
        if (available < 80) {
            if (visibleEditorWidth < 24.0f)
                std::fprintf(stderr, "visible folder editor: %.1f points (minimum 24)\n", visibleEditorWidth);
            Check(visibleEditorWidth >= 24.0f, "folder search editor is narrower than 24 points");
            minEditorWidth = ImMin(minEditorWidth, visibleEditorWidth);
        }
        Check(std::strcmp(search, "q") == 0, "folder search did not accept text");
        if (available < 80) {
            const auto escape = [&](int expectedCalls) {
                io.AddKeyEvent(ImGuiKey_Escape, true);
                draw();
                Check(search[0] == '\0' && clearedBeforeCallback, "compact folder editor must clear on Escape");
                draw();
                io.AddKeyEvent(ImGuiKey_Escape, false);
                draw();
                Check(escapes == expectedCalls, "folder Escape callback must run once per press");
            };
            click(otherControl);
            Check(ImGui::GetActiveID() != observedInputId && std::strcmp(search, "q") == 0,
                  "folder editor must keep its query when focus leaves");
            click(edit);
            Check(ImGui::GetActiveID() == observedInputId, "folder editor must regain focus");
            escape(1);

            click(edit);
            io.AddInputCharactersUTF8("q");
            draw();
            Check(std::strcmp(search, "q") == 0, "folder editor must accept new input after Escape");
            escape(2);
        }
        ImGui::ClearActiveID();
    }
    std::printf("%s folder toolbar %d%%: %zu widths, compact editor minimum %.1f points, Escape direct and after refocus\n",
                browser ? "browser" : "database", zoom, widths.size(), minEditorWidth);
}

void BrowserFolderSearchScroll() {
    auto& io = ImGui::GetIO();
    for (int available = 65; available <= 80; ++available) {
        width = available;
        constexpr float railWidth = 52.0f;
        const float shellWidth = railWidth + available;
        const std::string windowName = "Browser search scroll " + std::to_string(available);
        char query[32]{};
        aura::folder_tree::controls::RefreshMotion motion;
        bool pendingSearchHit = true;
        bool treeHitVisible = false;
        float shellScroll = 0.0f;
        float shellScrollMax = 0.0f;
        float treeScroll = 0.0f;
        const auto draw = [&] {
            controls.clear();
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(40, 40));
            ImGui::SetNextWindowSize(ImVec2(shellWidth, 260));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::Begin(windowName.c_str(), nullptr, ImGuiWindowFlags_NoTitleBar |
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
            // A docked shell below its content minimum can scroll horizontally.
            ImGui::SetNextWindowContentSize(ImVec2(shellWidth + 27.0f, 0.0f));
            ImGui::BeginChild("SidebarShellContent", ImVec2(shellWidth, 240), ImGuiChildFlags_None,
                ImGuiWindowFlags_HorizontalScrollbar);
            shellScroll = ImGui::GetScrollX();
            shellScrollMax = ImGui::GetScrollMaxX();
            ImGui::BeginChild("##SidebarRail", ImVec2(railWidth, 180));
            ImGui::EndChild();
            ImGui::SameLine(0, 0);
            ImGui::BeginChild("##SidebarContent", ImVec2(0, 180), ImGuiChildFlags_None,
                ImGuiWindowFlags_NoScrollbar);
            RenderFolderTreeExplorerToolbar("##BrowserFolderSearch", "Search folders", query, sizeof(query),
                "##BrowserSidebarRefreshBtn", false, "##BrowserLocateCurrentFolderBtn", true, motion,
                [&] { query[0] = '\0'; }, [] {}, [] {}, "Locate", nullptr);
            ImGui::BeginChild("##BrowserSystemFolderTree", ImVec2(-1, 80.0f));
            treeScroll = ImGui::GetScrollY();
            for (int row = 0; row < 12; ++row)
                ImGui::Text("Folder %d", row);
            // A deep result can extend past the shell on both axes.
            ImGui::Indent(21.0f);
            ImGui::Selectable("First matching folder", false, 0, ImVec2(float(available), 0.0f));
            treeHitVisible = ImGui::IsItemVisible();
            if (pendingSearchHit && query[0] != '\0') {
                #include "browser_search_reveal.inc"
                pendingSearchHit = false;
            }
            ImGui::Unindent(21.0f);
            ImGui::EndChild();
            ImGui::EndChild();
            ImGui::EndChild();
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::Render();
        };
        const auto click = [&](ImVec2 pos) {
            io.AddMousePosEvent(pos.x, pos.y);
            draw();
            io.AddMouseButtonEvent(0, true);
            draw();
            io.AddMouseButtonEvent(0, false);
            draw();
        };
        draw();
        draw();
        const ImRect idle = controls.front();
        Check(shellScrollMax > 0.0f && !treeHitVisible, "browser search probe must start with scrollable content");
        Check(idle.GetWidth() == available, "browser search probe idle width");
        click(ImVec2(idle.Min.x + 32.0f, idle.GetCenter().y));
        io.AddInputCharactersUTF8("QA");
        draw();
        draw();
        draw();
        const ImRect focused = controls.front();
        const float scrollAfterSearch = shellScroll;
        Check(std::strcmp(query, "QA") == 0, "browser folder query did not reach the search field");
        Check(!pendingSearchHit && treeScroll > 0.0f && treeHitVisible,
              "browser search did not reveal the matching tree row");
        click(ImVec2(idle.Min.x + 11.0f, idle.GetCenter().y));
        click(ImVec2(idle.Max.x - 13.0f, idle.GetCenter().y));
        const bool expectedQuery = std::strcmp(query, available < 80 ? "QA" : "") == 0;
        const bool sameRect = focused.Min.x == idle.Min.x && focused.Max.x == idle.Max.x &&
            focused.Min.y == idle.Min.y && focused.Max.y == idle.Max.y;
        if (scrollAfterSearch != 0.0f || !sameRect || !expectedQuery) {
            std::fprintf(stderr, "shell scroll %.1f, search [%.1f, %.1f] -> [%.1f, %.1f], query after icon-zone clicks '%s'\n",
                scrollAfterSearch, idle.Min.x, idle.Max.x, focused.Min.x, focused.Max.x, query);
        }
        Check(scrollAfterSearch == 0.0f && sameRect && expectedQuery,
              "browser search must keep its position and icon behavior when revealing a result");
        ImGui::ClearActiveID();
    }
    std::printf("browser search %d%%: 65–80 points, stable sidebar and editor, matching row scrolled into view\n", zoom);
}

void Commands() {
    const auto cmdMatches = SearchCommands::MatchCommandsByPrefix("");
    Check(!cmdMatches.empty(), "slash command registry");
    const char* kCmdMenuPopupId = "##SearchCmdMenuPopup";
    ImVec2 searchRectMin(200, 40), searchRectMax(850, 95);
    const ImVec4 COLOR_ACCENT(1,1,1,1);
    auto uiMix = [](ImVec4 a, ImVec4 b, float t) { return ImLerp(a,b,t); };
    auto acceptCommandBySelected = [] {};
    struct { int searchSuggestSelected = 0; bool searchSuggestUserSelected = false; } state;
    // Auto-fit, then anchor at a normal position, exactly at the right
    // boundary, one point beyond it, and near the edge of the minimum window.
    for (int frame = 0; frame < 5; ++frame) {
        width = frame == 4 ? 880 : 1180;
        ImGui::GetIO().DisplaySize = ImVec2(float(width), 560);
        if (frame == 2) searchRectMin.x = width - popup.GetWidth();
        if (frame == 3) searchRectMin.x += 1;
        if (frame == 4) searchRectMin.x = width - 180.0f;
        ImGui::NewFrame();
        ImGui::Begin("Search");
        measured = frame > 0;
        state.searchSuggestSelected = frame == 2 ? 1 : 0;
        Check(ShowHelp(kCmdMenuPopupId) == !measured, "syntax help visibility");
        columns = 0;
        #include "popup.inc"
        if (measured) {
            Check(columns == int(cmdMatches.size()) * 3, "missing command column");
            Check(popup.Min.x == std::min(searchRectMin.x, width - popup.GetWidth()), "popup anchor");
            std::printf("slash %d%% viewport=%d anchor=%.0f popup=%.0f..%.0f columns=%d\n",
                        zoom, width, searchRectMin.x, popup.Min.x, popup.Max.x, columns);
        }
        ImGui::End();
        ImGui::Render();
    }
}
} // namespace

int main() {
    for (int scale : {100, 125, 150, 175, 200}) {
        zoom = scale;
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(2560, 760);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.Fonts->AddFontFromFileTTF("assets/fonts/Inter.ttf", 14);
        ImFontConfig config;
        config.MergeMode = true;
        // Exercise full-em CJK advances even on hosts with narrower font metrics.
        config.GlyphMinAdvanceX = 14.0f;
        io.Fonts->AddFontFromFileTTF("assets/fonts/SourceHanSansSC-Regular.otf", 14, &config);
        auto& style = ImGui::GetStyle();
        style.FramePadding = ImVec2(8, 5);
        style.ItemSpacing = ImVec2(8, 6);
        style.ScaleAllSizes(scale / 100.0f);
        style.FontScaleMain = scale / 100.0f;
        for (auto lang : {AppLanguage::English, AppLanguage::Chinese, AppLanguage::Japanese}) {
            g_currentLanguage = lang;
            WrapBoundary(false);
            WrapBoundary(true);
        }
        Commands();
        FolderToolbar(false);
        FolderToolbar(true);
        BrowserFolderSearchScroll();
        ImGui::DestroyContext();
    }
}
