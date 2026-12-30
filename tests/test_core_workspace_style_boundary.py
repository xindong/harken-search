from pathlib import Path
import re

from main_cpp_split_files import MAIN_CPP_SPLIT_FILES


ROOT = Path(__file__).resolve().parents[1]
STYLE_HEADER = ROOT / "src" / "ui" / "CoreWorkspaceStyle.h"
STYLE_SOURCE = ROOT / "src" / "ui" / "CoreWorkspaceStyle.cpp"
SHELL_HEADER = ROOT / "src" / "ui" / "ModuleWindowShell.h"
SHELL_SOURCE = ROOT / "src" / "ui" / "ModuleWindowShell.cpp"
CPP_TEST = ROOT / "tests" / "test_core_workspace_style.cpp"
CMAKE = ROOT / "CMakeLists.txt"
BEHAVIOR = ROOT / "cmake" / "harken_search_behavior_tests.cmake"
MAIN_CPP = ROOT / "src" / "main.cpp"
FOLDER_TREE_CPP = ROOT / "src" / "BrowserFolderTree.cpp"
SETTINGS_STORE_CPP = ROOT / "src" / "AppSettingsStore.cpp"
SPLITTERS_CPP = ROOT / "src" / "WorkspaceSplitters.cpp"
SPLITTERS_HEADER = ROOT / "src" / "WorkspaceSplitters.h"
PRESET_DIAL_CPP = ROOT / "src" / "ProductModePresetDial.cpp"
MINI_WAVE_CACHE_CPP = ROOT / "src" / "MiniWaveTextureCache.cpp"
# UI code split out of main.cpp stays under the same scrollbar rules.
MAIN_SPLIT_SOURCES = tuple(ROOT / name for name in MAIN_CPP_SPLIT_FILES if name.endswith(".cpp"))
THEME_CPP = ROOT / "src" / "Theme.cpp"
BUILTIN_THEME_CPP = ROOT / "src" / "BuiltinThemeScheme.cpp"
FILE_INFO_CPP = ROOT / "src" / "FileInfoPanel.cpp"
PLAYLIST_QUICK_BAR_CPP = ROOT / "src" / "PlaylistQuickBar.cpp"
SCROLLBAR_HOST_CPP = ROOT / "src" / "TransientScrollbarHost.cpp"
AURO_WIDGETS_HEADER = ROOT / "src" / "HarkenSearchWidgets.h"
AURO_WIDGETS_SOURCE = ROOT / "src" / "HarkenSearchWidgets.cpp"
RUNTIME_CHROME = ROOT / "src" / "webui" / "src" / "components" / "runtime-twin" / "RuntimeChrome.tsx"
RUNTIME_TWIN_CSS = ROOT / "src" / "webui" / "src" / "components" / "runtime-twin" / "runtime-twin.css"


def read(path: Path) -> str:
    assert path.is_file(), f"required core-workspace file is missing: {path.relative_to(ROOT)}"
    return path.read_text(encoding="utf-8")


def between(text: str, start: str, end: str) -> str:
    start_index = text.index(start)
    end_index = text.index(end, start_index)
    return text[start_index:end_index]


def vertical_splitter_source() -> str:
    return between(read(SPLITTERS_CPP), "bool VerticalSplitter(", "// Draw a horizontal splitter")


def horizontal_splitter_source() -> str:
    """HorizontalSplitter ends WorkspaceSplitters.cpp; the dock code that used to follow it stays in main.cpp."""
    splitters = read(SPLITTERS_CPP)
    return splitters[splitters.index("bool HorizontalSplitter("):] + between(
        read(MAIN_CPP), "aura::ui::dock::DockLayout g_dockLayout;", "// Begin a dockable panel"
    )


def test_native_workspace_units_exist_and_are_registered_once():
    for path in (STYLE_HEADER, STYLE_SOURCE, SHELL_HEADER, SHELL_SOURCE, CPP_TEST):
        read(path)

    cmake = read(CMAKE)
    behavior = read(BEHAVIOR)
    app_sources = between(cmake, "set(APP_SOURCES", "# Platform abstraction layer")
    assert app_sources.count("src/ui/CoreWorkspaceStyle.cpp") == 1
    assert cmake.count("src/ui/ModuleWindowShell.cpp") == 1
    assert behavior.count("add_executable(TestCoreWorkspaceStyle ") == 1
    assert behavior.count("tests/test_core_workspace_style.cpp") == 1
    core_style_test = between(
        behavior,
        "add_executable(TestCoreWorkspaceStyle ",
        "add_test(NAME TestCoreWorkspaceStyle",
    )
    theme_test = between(
        behavior,
        "add_executable(TestThemeColors",
        "add_test(NAME TestThemeColors",
    )
    assert core_style_test.count("src/ui/CoreWorkspaceStyle.cpp") == 1
    assert theme_test.count("src/ui/CoreWorkspaceStyle.cpp") == 1
    assert behavior.count("src/ui/ModuleWindowShell.cpp") == 1
    assert behavior.count("NAME TestCoreWorkspaceStyleBoundary") == 1


def test_palette_is_supplied_without_a_second_global_theme_system():
    header = read(STYLE_HEADER)
    source = read(STYLE_SOURCE)
    combined = header + source

    assert "struct CoreWorkspacePaletteInput" in header
    assert "BuildCoreWorkspacePalette(const CoreWorkspacePaletteInput&" in header
    assert "functionalAccent" in combined
    assert "ThemeColors::current" not in combined
    assert "static CoreWorkspacePalette" not in combined
    assert "singleton" not in combined.lower()
    assert "registry" not in combined.lower()
    assert "AppState" not in combined
    assert "AudioEngine" not in combined
    assert "WebView2" not in combined
    assert "JSON" not in combined
    assert "IM_COL32" not in combined


def test_style_scope_is_raii_and_balances_only_its_own_pushes():
    header = read(STYLE_HEADER)
    source = read(STYLE_SOURCE)

    assert "class CoreWorkspaceStyleScope" in header
    assert "~CoreWorkspaceStyleScope" in header
    assert "CoreWorkspaceStyleScope(const CoreWorkspaceStyleScope&) = delete" in header
    assert "void reset()" in header
    assert "m_colorCount" in header and "m_varCount" in header
    assert "ImGui::PushStyleColor" in source
    assert "ImGui::PushStyleVar" in source
    assert "ImGui::PopStyleColor(m_colorCount)" in source
    assert "ImGui::PopStyleVar(m_varCount)" in source


def test_module_shell_is_visual_foundation_not_docking_engine():
    header = read(SHELL_HEADER)
    source = read(SHELL_SOURCE)
    combined = header + source

    for name in (
        "ModuleWindowMode",
        "Docked",
        "Floating",
        "Detached",
        "ModuleShellActivity",
        "Inactive",
        "Active",
        "Focused",
        "ModuleShellContentState",
        "Empty",
        "Loading",
        "Error",
        "Unavailable",
        "ModuleWindowShellScope",
    ):
        assert name in combined

    assert "CoreWorkspacePalette" in header
    assert "ImGui::BeginChild" in source
    assert "ImGui::EndChild" in source
    assert "DockBuilder" not in combined
    assert "ImGuiDockNode" not in combined
    assert "SaveIniSettings" not in combined
    assert "AppState" not in combined
    assert "AudioEngine" not in combined
    assert "Filter" not in combined
    assert "InfoPanel" not in combined


def test_foundation_keeps_one_line_and_compact_rhythm_in_cpp_contract():
    header = read(STYLE_HEADER)
    cpp_test = read(CPP_TEST)
    assert '#include "HarkenSearchMetrics.h"' in header
    for value in ("4.0f", "8.0f", "12.0f", "16.0f"):
        assert value in cpp_test
    assert "perimeter is one pixel" in cpp_test
    assert "splitter line is one pixel" in cpp_test
    assert "exactly three surface levels" in cpp_test
    assert "balances color stack" in cpp_test
    assert "balances BeginChild/EndChild" in cpp_test


def test_shipping_imgui_composes_the_workspace_palette_from_current_theme_tokens():
    main = read(MAIN_CPP)

    assert '#include "ui/CoreWorkspaceStyle.h"' in main
    assert '#include "ui/ModuleWindowShell.h"' in main
    assert "CoreWorkspacePaletteInput workspacePaletteInput" in main
    assert "BuildCoreWorkspacePalette(workspacePaletteInput)" in main
    assert "WorkspaceSurfaceBasis workspaceSurfaceBasis" in main
    assert "ResolveWorkspaceSurfaceLevels(workspaceSurfaceBasis)" in main
    for mapping in (
        "application = kCurrentTheme.mainWindowBG",
        "frame = kCurrentTheme.frameBgBase",
        "toolbar = kCurrentTheme.toolbarBG",
        "elevated = kCurrentTheme.dialogPanelBG",
        "lightChrome = kWorkspaceLightTheme",
        "applicationSurface = workspaceSurfaceLevels.application",
        "dockedSurface = workspaceSurfaceLevels.docked",
        "elevatedSurface = kUsePreWorkspaceSemanticColors",
        "perimeter = kCurrentTheme.chromeBorder",
        "splitter = kCurrentTheme.waveformSplitterLine",
        "primaryText = kCurrentTheme.interfaceText",
        "mutedText = kCurrentModules.results.secondaryText",
        "functionalAccent = kCurrentModules.controls.accent",
        "error = kCurrentTheme.wwiseConnectFail",
    ):
        assert mapping in main


def test_only_four_non_dark_builtins_restore_pre_workspace_semantic_surfaces():
    main = read(MAIN_CPP)
    composition = between(main, "const ThemeColorScheme& kCurrentTheme", "// Non-soft-chrome fallback")
    tool_palette = between(main, "const auto resolveDockToolPalette", "const auto pushDockToolBodyStyle")
    module_shell = between(main, "auto drawDockModuleShell", "// The Info title actions belong to the module shell")
    toolbar = between(main, 'BeginTransientScrollbarChild("Toolbar"', "// MAIN CONTENT AREA")
    waveform = between(main, 'BeginTransientScrollbarChild("WaveformPanel"', "// FLOATING PANELS")

    # The selective rollback is one policy branch: the four user-approved
    # built-ins return to the semantic tokens used immediately before 9830285.
    # Dark and custom themes keep the current depth resolver.
    for theme in ("Ocean", "LapisBlue", "JadeMist", "RoseCedar"):
        assert f"AppTheme::{theme}" in composition
    assert "AppTheme::Dark" not in composition.split("kUsePreWorkspaceSemanticColors", 1)[1].split(";", 1)[0]
    assert "workspacePaletteInput.elevatedSurface = kUsePreWorkspaceSemanticColors" in composition
    assert "kCurrentTheme.dialogPanelBG" in composition
    assert "workspaceToolbarSurface" in composition
    assert "kCurrentTheme.toolbarBG" in composition
    assert "workspaceDockTitleSurface" in composition
    assert "kLegacyDockTitleSurface" in composition

    # Current structure stays in place while only its surface inputs switch.
    assert "TransportContrast::Over(workspaceDockTitleSurface, body)" in tool_palette
    assert "sharedPalette ? palette.title : workspaceDockTitleSurface" in module_shell
    assert "kLegacyDockLaneSurface" in module_shell
    assert "kLegacyDockShellSurface" in module_shell
    assert "kUsePreWorkspaceSemanticColors" in module_shell
    assert "workspaceToolbarSurface" in toolbar
    assert "kLegacyWaveShellSurface" in waveform
    assert "ThemeColors::waveformPanelBG(waveformShellTheme)" in waveform
    assert "kLegacyTransportSurface" in waveform
    assert "transportColors.background" in waveform

    # Splitter ownership and interaction colors are deliberately not rolled back.
    assert "workspacePalette.splitter" in module_shell
    assert "workspacePalette.functionalAccent" in main


def test_docked_panels_begin_below_the_rendered_toolbar():
    main = read(MAIN_CPP)
    toolbar = between(main, 'BeginTransientScrollbarChild("Toolbar"', "// MAIN CONTENT AREA")
    assert "toolbarBottomY = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y" in toolbar
    assert "dockColumnTop = toolbarBottomY" in main
    for host in ("LeftDockColumn", "RightDockColumn"):
        child = between(main, f'"{host}",', ");")
        assert "ImGuiWindowFlags_NoBackground" in child


def test_shipping_dock_shell_has_one_perimeter_owner_and_no_decorative_layers():
    main = read(MAIN_CPP)
    title_bar = between(main, "auto drawDockTitleBar", "struct DockModuleShellLayout")
    module_shell = between(main, "auto drawDockModuleShell", "// The Info title actions belong to the module shell")

    assert "ImGui::GetColorU32(titleSurface)" in title_bar
    assert "sharedPalette ? palette.title : workspaceDockTitleSurface" in module_shell
    assert "AddRectFilledMultiColor" not in title_bar
    assert "AddLine" not in title_bar

    assert module_shell.count("dl->AddRect(") == 1
    assert module_shell.count("dl->AddLine(") == 1
    assert "kCoreWorkspaceMetrics.perimeterWidth" in module_shell
    assert "workspacePalette.splitter" in module_shell
    assert "ResolveModuleWindowShellVisual(workspacePalette, shellState)" in module_shell
    assert "shellVisual.borderColor" in module_shell
    for decorative_layer in (
        "AddRectFilledMultiColor",
        "shellInnerEdge",
        "contentAccentLine",
        "bodyAccent",
    ):
        assert decorative_layer not in module_shell


def test_filter_and_info_keep_their_internal_styles_and_receive_only_the_common_shell_perimeter():
    main = read(MAIN_CPP)
    sidebar_style = between(main, "static int PushSidebarShellStyle", "static int PushWaveformShellStyle")
    info_style = between(read(FILE_INFO_CPP), "int PushFileInfoShellStyle", "void RenderFileInfoPanelContent")
    module_shell = between(main, "auto drawDockModuleShell", "// The Info title actions belong to the module shell")

    assert "filterBrowserSelection" in sidebar_style
    assert "metadataPanelText" in info_style
    assert "CoreWorkspace" not in sidebar_style
    assert "CoreWorkspace" not in info_style
    assert "filterBrowserSelection" not in module_shell
    assert "infoPanelAccent" not in module_shell
    shared_body = between(main, "const auto renderToolContent", "const auto drawSimilarBodyPerimeter")
    assert "RenderSidebarPanelContent(state, sidebarScope)" in shared_body
    assert "RenderFileInfoPanelContent(state, width)" in shared_body
    for panel_id in ("##FloatingSidebar", "##FloatingFileInfo", "##DockedFilter", "##DockedFileInfo"):
        assert panel_id in main
    assert "beginSharedDockWindowHost(" in main
    assert main.count("ImGui::PushStyleColor(ImGuiCol_Border, workspacePalette.perimeter)") == 1


def test_filter_and_info_share_one_rounded_outer_shell_without_global_restyling():
    main = read(MAIN_CPP)
    theme = read(THEME_CPP)
    module_shell = between(main, "auto drawDockModuleShell", "// The Info title actions belong to the module shell")

    # Filter and Info are the two special module windows. Their outer shells
    # use the same canonical radius in both docked and floating/detached modes;
    # no one-sided join rule may square only the Info panel.
    assert "constexpr float kFilterInfoShellRadius" in main
    assert "aura::ui::workspace::kCoreWorkspaceMetrics.compactControlRadius" in main
    assert "dockJoinLeft" not in module_shell
    assert "RoundCornersRight" not in module_shell
    assert "RoundCornersTopRight" not in module_shell
    assert "RoundCornersBottomRight" not in module_shell
    assert "ImDrawFlags_RoundCornersAll" in module_shell
    assert "ImDrawFlags_RoundCornersTop" in module_shell
    assert "ImDrawFlags_RoundCornersBottom" in module_shell
    assert "layout.contentMin.x + 0.5f" in module_shell
    assert "layout.contentMax.x - 0.5f" in module_shell

    # One scoped Begin helper owns the outer radius/perimeter for the two
    # floating and two legacy-detached Filter/Info windows.
    assert "auto beginSharedDockWindowHost" in main
    assert main.count("beginSharedDockWindowHost(") >= 4
    assert "ImGuiStyleVar_WindowRounding, kFilterInfoShellRadius" in main

    # The targeted module fix must not flatten or globally normalize the rest
    # of Aris. The product baseline remains unchanged.
    baseline = between(
        theme,
        "void ThemeColors::applyStyleBaseline",
        "ThemeDialogStyleScope::ThemeDialogStyleScope",
    )
    assert "style.WindowRounding    = 0.0f" in baseline
    assert "style.ChildRounding     = 6.0f" in baseline
    assert "style.FrameRounding     = 4.0f" in baseline


def test_shipping_workspace_style_pushes_and_pops_stay_balanced():
    main = read(MAIN_CPP)

    body_style = between(main, "const auto pushDockToolBodyStyle", "constexpr float kDockShellVerticalInset")
    docked_appearance = between(main, "const auto pushDockedToolAppearance", "const auto popDockedToolAppearance")
    direct_style = main.replace(body_style, "").replace(docked_appearance, "")
    names = re.findall(
        r"const int (\w+) = (?:Push(?:Sidebar|FileInfo)ShellStyle\(ThemeColors::current\(\)\)"
        r"|pushDockToolBodyStyle\([^\n;]+\));",
        direct_style,
    )
    assert names
    assert "const int colors = PushFileInfoShellStyle(ThemeColors::current());" in body_style
    assert body_style.count("ImGui::PushStyleColor(") == 2
    assert "return colors + 2;" in body_style
    assert "bodyColors + scrollbarColors" in docked_appearance
    assert "return {palette.body, pushDockToolBodyStyle(palette)," in docked_appearance
    assert "ImGui::PopStyleColor(appearance.colors)" in between(
        main, "const auto popDockedToolAppearance", "const auto renderGroupedUtility"
    )
    appearance_pushes = main.count("const auto appearance = pushDockedToolAppearance(")
    assert appearance_pushes > 0
    assert main.count("popDockedToolAppearance(appearance);") == appearance_pushes
    for name in set(names):
        assert main.count(f"PopStyleColor({name})") == names.count(name)
    group_style = between(main, "const auto appearance = pushDockedToolAppearance(selected);",
                          "renderFloatingToolBody(selected, size")
    assert "beginFilterStyleFloatingWindow(" in group_style
    assert "popDockedToolAppearance(appearance);" in main
    waveform = between(main, 'BeginTransientScrollbarChild("WaveformPanel"', "// FLOATING PANELS")
    assert "ThemeColors::waveformPanelBG(waveformShellTheme)" in waveform
    assert "const ImVec4 waveShellEdge = workspacePalette.perimeter" in waveform
    assert "const ImVec4 waveShelfLine = workspacePalette.splitter" in waveform
    assert main.count("ImGui::PushStyleColor(ImGuiCol_WindowBg, workspacePalette.applicationSurface)") == 1
    assert main.count("// workspace application surface") == 2


def test_top_toolbar_search_respects_reserved_width_for_navigation():
    main = read(MAIN_CPP)
    search = between(main, "const bool historyAfterSearch", "float navCapsuleScreenX")

    assert "toolbarResultsRightScreenX - resultsHomeLeftScreenX" in search
    assert "historyReserveW - presetDialReserveW - toolbarDialRightInset - toolbarNavMinGap" in search
    assert "spaceAfterAnchor - compactNavWidth, searchMinW, searchMaxW" in search
    assert "spaceAfterAnchor - navReserveW, searchMinW, searchFitMaxW" in search
    assert 'DrawSearchField("##SearchBar"' in search
    assert "searchRectMax.x + historyReserveW" in search


def test_results_content_edge_is_compact_and_tab_labels_reject_settings_payloads():
    main = read(MAIN_CPP)
    center = between(main, "// Center Panel - File List", "// Right Column - File Info")
    settings_store = read(SETTINGS_STORE_CPP)
    load_settings = between(settings_store, "void LoadAppSettings", "// Tab presets (F-033)")
    save_settings = between(settings_store, "bool TrySaveAppSettings", "// Panel states (new unified system)")

    # Tabs, breadcrumb/path, table header and rows share one compact content
    # origin instead of the previous 20 px left moat.
    layout = read(ROOT / "src" / "ui" / "ResultsPanelLayout.h")
    assert "kContentInsetX = aura::ui::workspace::kCoreWorkspaceMetrics.space8" in layout
    assert "ImGuiStyleVar_WindowPadding, ImVec2(harken::results::kContentInsetX, 0.0f)" in center
    assert "ImVec2(20.0f, 2.0f)" not in center
    assert "constexpr float kBreadcrumbLabelIndentX = 0.0f" in center

    # A damaged settings value such as
    # `tab0_name=<mojibake>tab0_viewMode=1` must never reach visible UI or be
    # persisted again. Visible prefixes stay valid UTF-8 independently of the
    # source file's legacy encoding history.
    assert "SanitizeTabNameFromSettings" in settings_store
    assert "FindEmbeddedTabSettingsKey" in settings_store
    assert '"_viewMode="' in settings_store
    assert "SanitizeTabNameFromSettings(itName->second" in load_settings
    assert "SanitizeTabNameFromSettings(tab.name" in save_settings
    assert "visibleTabName" in center
    assert "L(TabPrefixDir)" in center
    assert "L(TabPrefixFilter)" in center
    assert "L(TabPrefixSearch)" in center
    assert "###Tab%d" in center
    assert "Utf8ToWidePermissive" in settings_store
    assert "Misc_AllFiles" in center


def test_all_resize_handles_share_the_three_dot_grip_logic():
    main = read(MAIN_CPP)
    style_header = read(STYLE_HEADER)
    shell_source = read(SHELL_SOURCE)

    assert "DrawThreeDotSplitterGrip" in style_header
    assert "DrawThreeDotSplitterGrip" in shell_source
    assert "drawList->AddLine" not in between(shell_source, "void ModuleWindowShellScope::drawResizeAffordance()", "ModuleWindowShellScope::~ModuleWindowShellScope")
    assert "DrawThreeDotSplitterGrip" in main
    vertical = vertical_splitter_source()
    horizontal = horizontal_splitter_source()
    assert "DrawThreeDotSplitterGrip" in vertical
    assert "DrawThreeDotSplitterGrip" in horizontal
    assert "ResolveThreeDotSplitterColor" in vertical
    assert "ResolveThreeDotSplitterColor" in horizontal
    assert "dl->AddLine(" not in vertical
    assert "dl->AddLine(" not in horizontal


def test_sidebar_rail_and_active_content_keep_the_original_internal_spacing():
    main = read(MAIN_CPP)
    rail = between(main, 'BeginTransientScrollbarChild("##SidebarRail"', 'BeginTransientScrollbarChild("##SidebarContent"')

    assert "ImGui::SameLine(0, 0);" in rail
    assert "WorkspacePanelGapPx" not in rail
    assert "AddRectFilled" not in rail


def test_docked_workspace_seams_share_the_reference_gap_without_shrinking_resize_targets():
    main = read(MAIN_CPP)
    shell = between(main, "auto drawDockModuleShell", "const ImVec2 laneEnd")
    vertical = vertical_splitter_source()
    assert "const float splitterWidth = WorkspacePanelGapPx() * 0.5f;" in main
    assert "layout.insetL = splitterWidth;" in shell
    assert "layout.insetR = splitterWidth;" in shell
    assert "kWorkspaceColumnSplitterHitWidth = 12.0f" in read(SPLITTERS_HEADER)
    assert 'InvisibleButton("##ResizeHit", ImVec2(kWorkspaceColumnSplitterHitWidth, height))' in vertical
    horizontal = horizontal_splitter_source()
    assert "if (!waveformSplitter &&" in horizontal

    meter = between(main, "// Meter resize handle", "// AUDITION_NATIVE_EXCEPTION: waveform-derived-meter")
    assert "const float handleWidth = 12.0f" in meter
    assert "InvisibleButton(\"##handle\", ImVec2(handleWidth" in meter
    assert "DrawThreeDotSplitterGrip" in meter
    assert "ResolveThreeDotSplitterColor" in meter


def test_workspace_splitter_dots_use_their_window_layer_below_covering_tools():
    main = read(MAIN_CPP)
    vertical = vertical_splitter_source()
    horizontal = horizontal_splitter_source()
    fallback = between(main, "for (int column = 0; column < 2; ++column)", "if (g_dockTestBandHintsVisible)")
    for splitter in (vertical, horizontal, fallback):
        assert "GetWindowDrawList()" in splitter
        assert "GetForegroundDrawList" not in splitter
    overlay_order = between(read(SPLITTERS_CPP), "void LayerWorkspaceSplitterOverlays(", "// Draw a vertical splitter")
    assert "ImGui::BringWindowToDisplayBehind(overlay, occluder)" in overlay_order
    assert "window->OuterRectClipped.Overlaps(overlay->OuterRectClipped)" in overlay_order
    assert "ImGuiWindowFlags_Popup" in overlay_order
    assert "LayerWorkspaceSplitterOverlays(workspaceWindow);" in main


def test_fallback_column_splitters_keep_the_full_hit_width_centered_on_the_seam():
    main = read(MAIN_CPP)
    gripper = between(main, "const auto leftOuterGrip =", "static std::string activeGripId")
    fallback = between(main, "for (int column = 0; column < 2; ++column)", "if (g_dockTestBandHintsVisible)")

    for side in ("Left", "Right"):
        assert f"PlanDockColumnOuterGrip(gripSnapshot, aura::ui::dock::DockSide::{side}, kWorkspaceColumnSplitterHitWidth)" in gripper
    assert "grip.rect.x = columnBoundaryX - grip.rect.width * 0.5f;" in fallback


def test_standalone_status_bar_anchors_to_the_full_dock_column_bottom():
    main = read(MAIN_CPP)
    status = between(main, "// STATUS BAR with Panel Toggle Buttons", 'BeginTransientScrollbarChild("StatusBar"')

    assert "if (!showDockedWaveform)" in status
    assert "ImGui::SetCursorScreenPos(ImVec2(viewport->WorkPos.x," in status
    assert "dockColumnTop + sideColumnHeight + ImGui::GetStyle().ItemSpacing.y" in status


def test_docked_results_budget_uses_the_real_table_and_the_splitter_limit():
    main = read(MAIN_CPP)
    budget = between(main, "const ImGuiID resultsHeightId =", "const float waveBandHeight =")
    assert "minContentHeight = std::max(requiredResultsH, baseContentHeight);" in budget
    # A hidden waveform also hides the quick bar, so its band must go back to the list.
    assert "reservedQuickBarHeight = showDockedWaveform ? playlistQuickBarHeight : 0.0f" in budget
    assert "mainWorkH - fixedOverhead - reservedQuickBarHeight;" in budget
    # Blank gaps close before the waveform (and its transport) is given up.
    assert "(fitsNormally || fitsWithWaveform(normalResultsH - resultsSpacingSaving))" in budget
    assert "tightResultsSpacing = showDockedWaveform ? !fitsNormally : harken::results::NeedsTightSpacing(" in budget
    assert "MinimumDockBandSpace(" in budget and "playlistQuickBarHeight - minimumBands" in budget
    assert "CanFitDockedWaveform(" in budget
    assert "CanFitDockedWaveform(roomWithWaveform, dockedWaveformFloor," in budget
    assert "resultsH > 0.0f ? std::max(resultsH, baseContentHeight) : 0.0f" in budget
    assert "showDockedWaveform ? dockedWaveformFloor : 0.0f" in budget
    assert "measuringWithBands = minimumBands > 0.0f && requiredResultsH <= 0.0f" in budget
    assert "!layoutVeryShortHeight && !measuringWithBands;" in budget
    assert "std::max(minContentHeight, bandAvailableHeight - minimumBands) : minContentHeight" in budget
    assert "bandCenterWidth, bandCenterFloor);" in budget
    assert "harken::results::LimitWaveformForRow(" in budget
    assert "GetFloat(resultsHeightId)" in budget
    assert "std::min(desiredWaveformH, maxWaveformH)" in budget
    # A table that starts below the clip edge never opens; it still has to ask for room.
    estimate = between(main, "ImRect resultsFeedbackBounds{};", "const ImGuiTable* const resultsTable")
    before = main[:main.index("ImRect resultsFeedbackBounds{};")][-1500:]
    assert "ImGui::GetCursorScreenPos().y - s_centerPanelMin.y + rowMetrics.rowHeight" in before
    assert "BeginTransientScrollbarTable(resultsTableName" in estimate
    assert main.count("measuredResultsHeight = savedResultsSpacing + harken::results::HeightForFirstRow(") == 2
    table = between(main, "const float librarySwitchBodyTop =", "// F-034 Relink:")
    assert "harken::results::HeightForFirstRow(" in table
    assert "librarySwitchBodyTop - s_centerPanelMin.y" in table
    assert "rowMetrics.rowHeight" in table and "ScrollbarSizes.y" in table
    jump = between(table, "if (state.scrollToSelected &&", "ImGuiListClipper clipper;")
    assert "InnerClipRect.Max.y - librarySwitchBodyTop" in jump
    assert "state.scrollToSelected = harken::results::ScrollToSelectedRow(" in jump
    assert "state.selectedResultIndex, actualRowHeight, bodyH, state.viewMode == ViewMode::Database" in jump
    layout = read(ROOT / "src" / "ui" / "ResultsPanelLayout.h")
    assert "database && bodyHeight < 2.0f * rowHeight" in layout
    assert "targetY - ImGui::GetWindowHeight() * 0.5f" in layout
    home = between(main, "renderLeftColumn(renderDockTabsInShell);", "// Right Column - File Info")
    assert home.index("renderResultsSurface(centerWidth,") < home.index("SetFloat(resultsHeightId,")
    assert main.count("SetFloat(resultsHeightId,") == 1  # floating copies cannot replace the home measurement
    splitter = between(main, 'HorizontalSplitter("##WaveformSplitter"', "const float waveformDockHeight =")
    assert "minWaveformH, maxWaveformH" in splitter


def test_bottom_waveform_uses_the_same_visible_gap_as_the_columns():
    main = read(MAIN_CPP)
    budget = between(main, "const float waveShellPad =", "const float minimumWaveform =")
    seam = between(main, "// BOTTOM - Waveform and Transport", 'BeginTransientScrollbarChild("WaveformPanel"')
    waveform_child = between(main, 'BeginTransientScrollbarChild("WaveformPanel"', "const auto& waveformShellTheme")

    assert "WorkspacePanelGapPx()" in budget
    assert "waveformPanelGapReserve" in budget and "waveformPanelGapReserve" in seam
    assert "ItemSpacing.y" not in seam
    assert "AddRectFilled" not in seam
    assert "ImGuiWindowFlags_NoBackground" in waveform_child


def test_lapis_blue_chrome_avoids_white_search_and_black_transport_seams():
    main = read(MAIN_CPP)
    controls = read(MAIN_CPP.parent / "ui" / "ToolbarSearchControls.h")
    toolbar_palette = between(controls, "inline Palette ResolveSearchPalette", "struct SearchFieldResult")

    assert "toolbarTheme = ThemeColors::current()" in main
    assert "toolbarTheme, toolbarTheme.toolbarBG, toolbarTheme.frameBgBase, toolbarTheme.interfaceText" in main
    for token in ("toolbarAccent", "controlAccent", "searchButtonBG", "resultsSelection"):
        assert f"theme.{token}" in toolbar_palette
    assert "AppTheme::" not in toolbar_palette and "IM_COL32" not in toolbar_palette
    builtin = read(BUILTIN_THEME_CPP)
    assert "s.transportBarBG         = H(0xff223a52)" in builtin
    assert "s.transportBarBG         = H(0xff000000)" not in builtin
    assert "const ImVec2 tableMin(winPos.x, ImGui::GetCursorScreenPos().y);" in main
    assert "ImGui::GetWindowPos().x + ImGui::GetWindowSize().x" in main
    assert "splitterLaneSurface" not in vertical_splitter_source()
    theme_apply = read(ROOT / "src" / "AppThemeApply.cpp")
    for theme in ("Dark", "Ocean", "RoseCedar", "JadeMist"):
        assert f"case AppTheme::{theme}:" in theme_apply


def test_browser_path_hover_uses_results_semantics_without_a_new_border():
    main = read(MAIN_CPP)
    path_row = between(
        main,
        "// --- Row 1: parent button + path bar + open button ---",
        "if (pathEnter)",
    )
    path_call_start = path_row.index('DrawUnifiedSearchInput(\n                "##BrowserPathInput"')
    path_call = path_row[path_call_start : path_call_start + 420]

    assert "browserPathHoverBg" in path_row
    assert "kCurrentModules.results.header" in path_row
    assert "kCurrentModules.results.selection" in path_row
    assert "kCurrentModules.results.text" in path_row
    assert "const ImVec4 browserPathFrameBg" in path_row
    assert "browserPathInputFocused" in path_row
    assert "browserPathHitHovered ? browserPathHoverBg" in path_row
    assert "ImGui::PushStyleColor(ImGuiCol_FrameBg, browserPathFrameBg)" in path_row
    assert "ImGuiMouseCursor_Hand" in path_row
    assert "true" in path_call
    assert "AddRect(" not in path_row


def test_dock_widths_round_trip_in_workspace_units():
    main = read(MAIN_CPP)
    commit = between(main, "static void MirrorDockCommitToPanel", "static void ApplyDockedPanel(")
    assert "logicalRect.width = aura::ui::dpi::LogicalPx(incoming.width);" in commit
    assert "ApplyDockCommitToPanel(mirror, side, logicalRect);" in commit
    assert "const float logicalWidth = aura::ui::dpi::LogicalPx(rect.width);" in commit
    assert "state.panelSidebar.dockedWidth = logicalWidth;" in commit
    assert "state.panelFileInfo.dockedWidth = logicalWidth;" in commit
    assert "state.panelSimilarSounds.dockedWidth = logicalWidth;" in commit
    assert "vertical ? panel.dockedHeight : workspacePx(panel.dockedWidth)" in main


def test_docked_info_actions_use_the_scaled_title_and_body_boundary():
    main = read(MAIN_CPP)
    assert "const float infoDockTitleHeight = workspacePx(24.0f);" in main
    assert 'displayedTool == "info" ? infoDockTitleHeight : 24.0f' in main
    assert 'false, infoDockTitleHeight, "info");' in main
    assert "drawFileInfoTitleActions(state, rightShell, rightShell.insetT)" in main
    assert "drawFileInfoTitleActions(state, shell, shell.insetT)" in main


def test_soundstage_sector_uses_the_transport_scale_for_all_geometry():
    main = read(MAIN_CPP)
    sector = between(main, 'GetID("##CenterSenseInline")', "PathStroke(colLine, 0, lw);")
    assert "std::round(csPos.x + workspacePx(20.0f))" in sector
    assert "const float rIn = workspacePx(4.0f)" in sector
    assert "rIn + workspacePx(1.8f)" in sector
    assert "rOut - workspacePx(2.2f)" in sector
    assert "const float lw = workspacePx(1.5f);" in sector


def test_browser_path_input_and_hit_area_share_explicit_remaining_row_width():
    main = read(MAIN_CPP)
    path_row = between(
        main,
        "// --- Row 1: parent button + path bar + open button ---",
        "if (pathEnter)",
    )

    assert "const float browserPathInputWidth" in path_row
    assert "ImGui::GetContentRegionAvail().x" in path_row
    assert "openButtonWidth" in path_row
    assert "ImGui::GetStyle().ItemSpacing.x" in path_row
    assert "browserPathHitMin.x + browserPathInputWidth" in path_row
    assert "ImGuiInputTextFlags_EnterReturnsTrue,\n                browserPathInputWidth," in path_row
    assert "ImGui::PushItemWidth(-parentButtonWidth" not in path_row


def test_transport_is_36_design_pixels_and_pitch_group_shares_one_column_center():
    main = read(MAIN_CPP)
    waveform = between(
        main,
        "const float waveQuickBarH",
        "// Waveform display with region selection",
    )
    pitch = waveform[waveform.index("// PITCH WHEEL") :]

    assert "const float waveTransportH = workspacePx(36.0f);" in waveform
    assert "const float kBarH = waveTransportH;" in waveform
    assert "const float waveTransportH = 40.0f;" not in waveform
    assert "const float kBarH    = 40.0f;" not in waveform

    assert "const float pitchColumnWidth =" in pitch
    assert "pitchColumnOriginX + (pitchColumnWidth - pitchWheelWidth) * 0.5f" in pitch
    assert "pitchColumnOriginX + pitchColumnWidth" in pitch
    assert "Dummy(ImVec2(pitchWheelPadding, 0))" not in pitch


def test_results_frame_has_one_complete_rounded_two_pixel_waveform_color_owner():
    main = read(MAIN_CPP)
    center_setup = between(main, "// Center list: results* tokens", "// Right Column - File Info")
    assert "const ImVec4 centerResultsOutline = centerResults.frameOutline;" in center_setup
    assert "const ImVec4 centerResultsOutline = workspacePalette.perimeter;" not in center_setup
    assert "ImGuiStyleVar_ChildBorderSize" not in center_setup
    assert 'BeginTransientScrollbarChild("CenterFileList", ImVec2(surfaceWidth, surfaceHeight), ImGuiChildFlags_AlwaysUseWindowPadding,' in center_setup
    assert center_setup.count("centerResultsDrawList->AddRect(") == 1
    assert "ImGui::GetForegroundDrawList(ImGui::GetMainViewport())" not in center_setup
    assert center_setup.index("centerResultsDrawList->PushClipRectFullScreen();") < center_setup.index("centerResultsDrawList->AddRect(")
    assert center_setup.index("centerResultsDrawList->AddRect(") < center_setup.index("centerResultsDrawList->PopClipRect();")
    assert "s_centerPanelMin.x + 0.5f" in center_setup
    assert "s_centerPanelMax.x - 0.5f" in center_setup
    # Results is the visual focus. The pre-normalization implementation used
    # a dedicated 2 px frame; it must not collapse back to the generic 1 px
    # dock-shell perimeter even though it shares the waveform shell color.
    assert "constexpr float kResultsPerimeterWidth = 2.0f;" in center_setup
    assert "constexpr float kResultsPerimeterRounding = 7.0f;" in center_setup
    assert "kResultsPerimeterWidth);" in center_setup
    assert "kResultsPerimeterRounding," in center_setup
    assert "ImDrawFlags_RoundCornersAll," in center_setup
    assert "kCoreWorkspaceMetrics.perimeterWidth);" not in center_setup
    assert "ImDrawFlags_None" not in center_setup


def test_results_frame_uses_the_table_layer_even_when_browser_has_no_rows():
    main = read(MAIN_CPP)
    center_setup = between(main, "// Center list: results* tokens", "// Right Column - File Info")

    assert "ImDrawList* centerResultsDrawList = nullptr;" in center_setup
    assert "centerResultsDrawList = ImGui::GetWindowDrawList();" in center_setup
    assert center_setup.count("centerResultsDrawList = ImGui::GetWindowDrawList();") >= 2
    assert center_setup.index("if (BeginTransientScrollbarTable(resultsTableName,") < center_setup.rindex("centerResultsDrawList = ImGui::GetWindowDrawList();")
    assert center_setup.index("ImGui::EndTable();") < center_setup.index("centerResultsDrawList->AddRect(")
    assert "ImGui::GetForegroundDrawList(ImGui::GetMainViewport())" not in center_setup
    assert "centerResultsDrawList->AddRect(" in center_setup


def test_default_docked_results_match_the_side_shell_vertical_insets():
    main = read(MAIN_CPP)
    home_results = between(main, "renderLeftColumn(renderDockTabsInShell);", "// Right Column - File Info")
    assert re.search(
        r"ImGui::SetCursorScreenPos\(ImVec2\(resultsHomePos\.x,\s*"
        r"resultsHomePos\.y \+ kDockShellVerticalInset\)\);\s*"
        r"renderResultsSurface\(centerWidth,\s*availHeight - 2\.0f \* kDockShellVerticalInset\);",
        home_results,
    ), "The default results child must inset both vertical edges, not just its drawn frame."

    shell_layout = between(main, "struct DockModuleShellLayout", "auto drawDockModuleShell")
    assert "constexpr float kDockShellVerticalInset = aura::ui::workspace::kCoreWorkspaceMetrics.space4;" in main
    assert "float insetT = kDockShellVerticalInset;" in shell_layout
    assert "float insetB = kDockShellVerticalInset;" in shell_layout
    home_slot = between(main, "const aura::ui::dock::DockRect resultsHomeRect{", "};")
    assert "resultsHomePos.x, resultsHomePos.y, centerWidth, availHeight" in home_slot


def test_folder_search_inherits_sidebar_semantic_colors_in_both_views():
    main = read(MAIN_CPP)
    toolbar = between(main, "void RenderFolderTreeExplorerToolbar", "\n}\n")
    assert "ResolveSearchPalette(ThemeColors::current()," in toolbar
    for color in ("ChildBg", "FrameBg", "Text"):
        assert f"ImGui::GetStyleColorVec4(ImGuiCol_{color})" in toolbar
    assert "harken::toolbar::DrawSearchField(" in toolbar
    assert "browserSource.searchId,\n                L(Filter_SearchFolder)" in read(FOLDER_TREE_CPP)
    assert "databaseSource.searchId,\n                L(Filter_SearchFolder)" in main
    assert "ImGuiCol_FrameBg,              leftPanelInput" in main
    assert "ImGuiCol_Border,               leftPanelOutline" in main
    assert "ImGuiCol_Text,                 leftPanelText" in main


def test_folder_tree_search_preserves_refresh_and_locate_action_width():
    main = read(MAIN_CPP)
    folder_tree = read(FOLDER_TREE_CPP)
    toolbar = between(main, "void RenderFolderTreeExplorerToolbar", "\n}\n")
    sources = between(folder_tree, "ExplorerSource BrowserExplorerSource", "void RenderRelatedPathsExplorerPane")

    assert "2.0f * (kButtonGap + aura::folder_tree::controls::kButtonSize) + 2.0f" in toolbar
    assert "ImGui::GetCurrentWindow()->ClipRect.Max.x - ImGui::GetCursorScreenPos().x" in toolbar
    assert "wrapActions = visibleWidth < 80.0f + searchReserve" in toolbar
    assert "wrapActions ? visibleWidth : visibleWidth - searchReserve" in toolbar
    assert "if (!wrapActions) ImGui::SameLine(0, kButtonGap);" in toolbar
    assert "searchOptions.compact = searchWidth < 80.0f;" in toolbar
    assert "searchBufSize, searchWidth, palette, searchOptions);" in toolbar
    assert "InputTextWithHint" not in toolbar
    assert "search.cleared" in toolbar and "onSearchEscape();" in toolbar
    assert "DrawButton(refreshId, ICON_LC_REFRESH, true," in toolbar
    assert "DrawButton(locateId, ICON_LC_FOLDER_OPEN, canLocate," in toolbar
    assert "&refreshMotion, refreshBusy)" in toolbar
    assert "browserSource.locateId,\n                canLocateCurrent,\n                controls.refresh," in folder_tree
    assert "databaseSource.locateId,\n                locateTarget != nullptr,\n                controls.refresh," in main
    assert "ImGui::SetNextItemWidth(-searchReserve)" not in toolbar
    for action_id in (
        "##BrowserFolderSearch", "##BrowserSidebarRefreshBtn", "##BrowserLocateCurrentFolderBtn",
        "##FolderSearch", "##SidebarRefreshBtn", "##LocateBtn",
    ):
        assert action_id in sources
    assert (main + folder_tree).count("RenderFolderTreeExplorerToolbar(") == 3


def test_three_metadata_pickers_use_the_sidebar_input_surface_in_every_theme():
    main = read(MAIN_CPP)
    metadata = between(main, "// Section 2: 元数据过滤", "// Section 3: 播放列表")

    assert "const bool useLapisBlueMetadataSearchSurface = state.settings.theme == AppTheme::LapisBlue;" in metadata
    for input_id in ("##ArtistFilter", "##AlbumFilter", "##CategoryFilter"):
        assert f'"{input_id}"' in metadata
    picker_input = between(main, "static void DrawSidebarMetadataPickerField(", "const ImVec2 inputMin")
    assert "PushSidebarMetadataInputColors();" in picker_input
    assert "inputOptions.inputFlags = ImGuiInputTextFlags_AutoSelectAll;" in picker_input
    assert "inputOptions.width = fieldWidth;" in picker_input
    assert "inputOptions.inheritContextColors = true;" in picker_input
    assert "aura::ui::TextInput(inputId, &visible, inputOptions)" in picker_input
    assert picker_input.index("PushSidebarMetadataInputColors();") < picker_input.index("aura::ui::TextInput(")
    assert "ImGui::PopStyleColor(6);" in picker_input

    key_call = metadata[metadata.index('DrawUnifiedSearchInput("##KeyFilter"') :][:320]
    assert "useLapisBlueMetadataSearchSurface" in key_call
    assert metadata.count("useLapisBlueMetadataSearchSurface") == 2
    assert "ImGuiCol_FrameBg,              leftPanelInput" in main
    assert "ImGuiCol_Border,               leftPanelOutline" in main
    assert "ImGuiCol_Text,                 leftPanelText" in main


def test_toolbar_has_one_theme_derived_top_highlight_owner():
    main = read(MAIN_CPP)
    toolbar_backdrop = between(
        main,
        "// One shallow command plane; its bottom edge owns this adjacency.",
        "const ImVec4 kToolbarChromeText")

    assert "kToolbarTopHighlightHeight = 1.5f" in toolbar_backdrop
    assert "toolbarTheme.toolbarBG" in toolbar_backdrop
    assert "toolbarTheme.controlAccent" in toolbar_backdrop
    assert "toolbarTheme.chromeBorder" in toolbar_backdrop
    assert toolbar_backdrop.count("dl->AddRectFilledMultiColor(") == 1
    assert toolbar_backdrop.count("dl->AddLine(") == 1
    assert "state.settings.theme" not in toolbar_backdrop
    assert "toolbarTopSheen" not in toolbar_backdrop
    assert "toolbarBottomShade" not in toolbar_backdrop


def test_lapis_secondary_results_text_stays_readable_on_navy_surface():
    assert "case AppTheme::LapisBlue:" in read(ROOT / "src" / "AppThemeApply.cpp")
    assert "s.resultsSecondaryText   = H(0xffd7e3ef);" in read(BUILTIN_THEME_CPP)


def test_system_menu_font_keeps_161_proportional_mapping():
    settings = read(ROOT / "src" / "AppState.h")
    windows = read(ROOT / "src" / "WindowsMain.cpp")
    mapping = " ".join(between(windows, "float GetMenuFontSizePx()", "ImFont* GetMenuUIFont()").split())
    assert "kChromeFontPx = 14;" in settings
    assert "kDefaultMenuFontPx = 16;" in settings
    assert "kDefaultReadingFontPx = 18;" in settings
    assert "kMaxReadingFontPx = 36;" in settings
    assert "g_readingRegular ? g_readingRegular->LegacySize : (float)kDefaultReadingFontPx" in mapping
    assert "(float)kDefaultMenuFontPx * (readingPx / (float)kDefaultReadingFontPx)" in mapping
    assert "return std::clamp(std::round(scaled), (float)kDefaultMenuFontPx, (float)kMaxReadingFontPx);" in mapping


def test_list_font_upper_bound_survives_load_and_editing():
    settings = read(ROOT / "src" / "AppState.h")
    main = read(SETTINGS_STORE_CPP)
    fields = read(ROOT / "src" / "SettingsFields.inl")
    assert "kMaxListFontPx = 36;" in settings
    assert "std::clamp(ParseInt(itList->second, kDefaultListFontPx), 10, kMaxListFontPx)" in main
    assert "std::clamp(value,10,kMaxListFontPx)" in fields


def test_top_menu_uses_the_system_font_scope():
    main = read(MAIN_CPP)
    theme = read(THEME_CPP)
    windows = read(ROOT / "src" / "WindowsMain.cpp")
    header = between(main, "// TOP MENU BAR", "// TOP TOOLBAR")
    host = between(header, "const float baseMenuFontPx", "ImGui::BeginMainMenuBar()")
    bar = between(header, "if (ImGui::BeginMainMenuBar())", "ImGui::EndMainMenuBar();")
    assert "ImGuiWindowFlags_MenuBar" not in header
    assert "const float baseMenuFontPx = GetMenuFontSizePx();" in host
    assert "float menuBarFontPx = baseMenuFontPx;" in host
    assert "std::max(static_cast<float>(kChromeFontPx), menuBarFontPx) * menuScale" in host
    assert "ImGui::PushFont(menuFont, GetMenuChromeFontPushSize(menuFont, hostFontPx));" in host
    assert "ThemeMenuBarStyleScope menuBarChrome(menuFont, menuBarFontPx);" in bar
    assert "ThemeMenuPopupShellScope menuPopupShell(true, baseMenuFontPx);" in bar

    for title in ("File", "Edit", "View", "Database", "Playlist", "Tools", "Settings", "Help"):
        popup = between(bar, f"ImGui::BeginMenu(L(Menu_{title}))", f"menuChrome{title}.reset();")
        assert f"ThemeMenuPopupStyleScope menuChrome{title}(GetUIFontRegular());" in popup
    assert re.search(r"\b(?:ReadingTextScope|MenuTextScope)\s+\w+", bar) is None
    chrome_scope = between(windows, "ChromeTextScope::ChromeTextScope()", "ChromeTextScope::~ChromeTextScope()")
    assert re.search(r"if \(!InMenuChromeScope\(\)\)\s*\{\s*ImGui::PushFont\(g_uiFontRegular\);", chrome_scope)

    bar_style = between(theme, "ThemeMenuBarStyleScope::ThemeMenuBarStyleScope", "void ThemeMenuBarStyleScope::reset")
    assert "const float desiredTextPx = textSizePx * scale;" in bar_style
    assert re.search(r"PushMenuTextFont\(textFont,[^;]*desiredTextPx[^;]*\);", bar_style)
    popup_style = between(theme, "ThemeMenuPopupStyleScope::ThemeMenuPopupStyleScope",
                          "ThemeMenuPopupShellScope::ThemeMenuPopupShellScope")
    assert "const float textSizePx = s_menuPopupTextSizePx;" in popup_style
    assert "PushMenuTextFont(textFont ? textFont : ImGui::GetFont(), textSizePx * scale, m_pushedFont);" in popup_style
    popup_shell = between(theme, "ThemeMenuPopupShellScope::ThemeMenuPopupShellScope",
                          "bool ThemeMenuPopupShellScope::beginContextItem")
    assert "m_textSizePx(std::max(kMenuPopupMinTextPx, textSizePx))" in popup_shell
    assert "s_menuPopupTextSizePx = m_textSizePx;" in popup_shell


def test_shared_tools_menu_keeps_the_system_popup_font_scope():
    main = read(MAIN_CPP)
    shared_shell = between(main, "ThemeMenuPopupShellScope menuPopupShell(true, baseMenuFontPx);", "menuPopupShell.reset();")
    tools = between(shared_shell, "ImGui::BeginMenu(L(Menu_Tools))", "ImGui::BeginMenu(L(Menu_Settings))")
    assert tools.index("ThemeMenuPopupStyleScope menuChromeTools(GetUIFontRegular());") < tools.index("RenderToolsMenuItems(state);")
    assert re.search(r"RenderToolsMenuItems\(state\);\s*\}\s*menuChromeTools\.reset\(\);\s*ImGui::EndMenu\(\);", tools)


def test_results_file_path_column_fills_trailing_width():
    main = read(MAIN_CPP)
    assert "ImGuiTableFlags_SizingStretchProp" in between(main, "// File table with sortable columns", "// Table ID V5")
    assert "ImGui::TableSetupColumn(L(Col_FilePath), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultHide" in main
    assert "DateAdded; FilePath stretches" in main


def test_open_source_preset_dial_is_not_edition_gated():
    main = read(MAIN_CPP)
    preset_surface = between(
        main,
        "// F-034: Column view preset dial",
        "// CMD_MENU popup",
    )

    assert 'ProductEdition::hasFeature("column_preset_dial")' not in preset_surface
    assert 'ProductEdition::hasFeature("column_preset_dial")' not in read(PRESET_DIAL_CPP)
    assert "RenderPresetDial(state);" in preset_surface


def test_open_source_preset_dial_seeds_defaults_before_settings_early_returns():
    main = read(SETTINGS_STORE_CPP)
    load_settings = between(main, "void LoadAppSettings", "// Tab presets (F-033)")
    seed = load_settings.index("InitDefaultColumnPresets(state)")
    empty_path_return = load_settings.index("if (g_appSettingsPathUtf8.empty()) return;")
    empty_file_return = load_settings.index("if (kv.empty()) return;")

    assert seed < empty_path_return < empty_file_return


def test_preset_dial_is_positioned_inside_the_compact_toolbar_clip_rect():
    main = read(MAIN_CPP)
    toolbar = between(main, "// TOP TOOLBAR - Search and Buttons", "// MAIN CONTENT AREA")
    preset_surface = between(
        main,
        "// F-034: Column view preset dial (single open-source surface)",
        "// CMD_MENU popup",
    )

    assert "toolbarWindowPos.x + ImGui::GetWindowContentRegionMax().x" in toolbar
    assert "toolbarWindowPos.y + presetDialY" in toolbar
    assert "ImGui::SetCursorScreenPos(presetDialRect.Min);" in preset_surface


def test_preset_dial_right_edge_follows_the_results_panel_right_edge():
    main = read(MAIN_CPP)
    toolbar = between(main, "// TOP TOOLBAR - Search and Buttons", "// MAIN CONTENT AREA")

    # The toolbar and docked workspace must consume one width calculation.
    # When Info is docked, subtract its real width and splitter lane so the
    # preset dial ends exactly at the Results panel's right edge.
    assert "const float toolbarResultsRightScreenX" in toolbar
    assert "rightDockSlotRequired ? (rightDockColumnWidth + splitterWidth) : 0.0f" in toolbar
    assert "toolbarFlowInput.toolbarMaxX = toolbarResultsRightScreenX;" in toolbar
    assert "toolbarFlowInput.toolbarMaxX = toolbarContentRightScreenX;" not in toolbar
    assert "const float toolbarDialRightInset = showRightColumn ? 0.0f : toolbarNavRightPad;" in toolbar
    assert "toolbarFlowInput.rightInset = toolbarDialRightInset;" in toolbar
    assert "toolbarFlowInput.rightInset = toolbarNavRightPad;" not in toolbar

    toolbar_begin = main.index('BeginTransientScrollbarChild("Toolbar"')
    right_width = main.index("float rightPanelWidth = showRightColumn")
    assert right_width < toolbar_begin
    assert main.count("float rightPanelWidth = showRightColumn") == 1


def test_preset_dial_owns_a_reserved_toolbar_lane_after_navigation():
    main = read(MAIN_CPP)
    toolbar = between(main, "// TOP TOOLBAR - Search and Buttons", "// MAIN CONTENT AREA")
    preset_surface = between(
        main,
        "// F-034: Column view preset dial (single open-source surface)",
        "// CMD_MENU popup",
    )

    # Production drawing consumes one resolved flow: every navigation item,
    # scan/refresh/more action, and the dial use the slots verified by the C++
    # geometry tests. Merely naming independent rectangles is not sufficient.
    assert "ToolbarFlowLayoutInput toolbarFlowInput" in toolbar
    assert "ResolveToolbarFlowLayout(toolbarFlowInput)" in toolbar
    assert "toolbarFlow.itemSlots[i]" in toolbar
    assert "toolbarFlow.itemSlots[5]" in toolbar
    assert "toolbarFlow.navCapsule" in toolbar
    assert "toolbarFlow.presetDial" in toolbar
    assert "ImGui::SetCursorScreenPos(presetDialRect.Min);" in preset_surface
    assert "toolbarNavRect.Max.x <= presetDialRect.Min.x - kPresetDialGap" not in preset_surface

    # The former independent placement used only the Info-panel width and had
    # no knowledge of the actual navigation rectangle.
    assert "contentMaxX - rPanelW - kPresetDialWidth" not in preset_surface


def test_primary_search_uses_the_scoped_toolbar_input_material():
    main = read(MAIN_CPP)
    toolbar = between(main, "// TOP TOOLBAR - Search and Buttons", "// MAIN CONTENT AREA")

    call = between(toolbar, 'DrawSearchField("##SearchBar"', "inputReturn = search.submitted")
    assert "toolbarSearchPalette, harken::toolbar::SearchFieldOptions{" in call
    assert "true, state.searchExactModeLocked, searchFocusRequested" in call
    controls = read(MAIN_CPP.parent / "ui" / "ToolbarSearchControls.h")
    material = between(controls, "inline SearchFieldResult DrawSearchField(", "const auto iconPressed")
    assert "AddRectFilled(start, end, ImGui::GetColorU32(palette.searchFill)" in material
    assert "ImGuiCol_FrameBg, transparent" in controls


def test_preset_dial_has_shadow_without_a_perimeter_card():
    # RenderPresetDial is the last function of the file.
    preset = read(PRESET_DIAL_CPP).split("bool RenderPresetDial", 1)[1]

    assert "dialShadow" in preset
    assert "AddRectFilledMultiColor" in preset
    assert "AddRect(" not in preset
    assert "AddCircle(" not in preset


def test_runtime_twin_maps_native_toolbar_slots_without_overlay_coordinates():
    chrome = read(RUNTIME_CHROME)
    css = read(RUNTIME_TWIN_CSS)

    assert 'className="toolbar-nav-flow"' in chrome
    assert 'className="toolbar-primary-nav top-modes"' in chrome
    assert 'className="preset-dial-slot"' in chrome
    assert 'className="toolbar-secondary-actions"' in chrome
    assert "modes.slice(0, 3)" in chrome
    assert "modes.slice(3)" in chrome
    assert ".runtime-twin .toolbar-nav-flow{" in css
    assert ".runtime-twin .preset-dial-slot{" in css
    assert ".runtime-twin .toolbar-secondary-actions{" in css
    assert ".runtime-twin .preset-dial{position:absolute;inset:0" in css
    assert ".runtime-twin .preset-dial{position:absolute;right:538px" not in css


def test_runtime_twin_exposes_the_four_native_visual_contracts():
    css = read(RUNTIME_TWIN_CSS)

    assert "--rt-results-outline:#43586f" in css
    assert ".runtime-twin .file-table{border:1px solid var(--rt-results-outline)" in css
    assert "--rt-filter-input:#e8edf3" in css
    assert "--rt-filter-input-text:#000" in css
    assert ".runtime-twin .folder-search>input{background:var(--rt-filter-input)" in css
    assert ".runtime-twin .runtime-toolbar:before{" in css
    assert "linear-gradient(90deg,var(--rt-toolbar-highlight-start),var(--rt-toolbar-highlight-end))" in css


def test_waveform_zoom_scrollbar_is_transient_independently_and_never_shown_at_one_x():
    header = read(STYLE_HEADER)
    source = read(STYLE_SOURCE)
    main = read(MAIN_CPP)
    scroll = between(
        main,
        "// Horizontal scroll bar directly below waveform",
        "// 🚀 UNIFIED WAVEFORM FOOTER",
    )

    assert "TransientScrollbarVisibilityInput" in header
    assert "kTransientWaveformScrollbarZoomThreshold" in header
    assert "kTransientScrollbarIdleSeconds" in header
    assert "ShouldShowTransientScrollbar" in source
    assert "kTransientWaveformScrollbarIdleSeconds" not in header
    assert "ShouldShowTransientWaveformScrollbar" not in source
    assert "s_waveformScrollBarLastInteractionAt" not in main
    assert "showTransientWaveformScrollbar" in scroll
    assert "if (showTransientWaveformScrollbar)" in scroll
    assert "waveformScrollbarRegionId" in scroll
    assert "transientScrollbarController.shouldShow(\n                    waveformScrollbarRegionId" in scroll
    assert "transientScrollbarController.reportInteraction(\n                waveformScrollbarRegionId" in main
    assert "waveformScrollBarEligible" in scroll
    assert 'ImGui::InvisibleButton("##WaveScrollBar"' in scroll
    assert "ImGuiButtonFlags_AllowOverlap" in scroll
    assert (
        "float waveformHeight = std::max(24.0f, panelAvailH - waveFileNameBarHeight"
        " - waveFooterGap - waveFooterEdge);" in main
    )
    assert "waveScrollBarHeight + waveFooterGap" not in main
    assert "waveformPos.y + waveformHeight - scrollBarHeight - scrollOverlayInset" in scroll
    assert "const ImVec2 footerPos(waveformPos.x, waveformPos.y + waveformHeight + waveFooterGap);" in main
    assert "Ctrl+Scroll Zoom" not in scroll


def test_outer_dock_band_splitters_share_the_layout_floor():
    main = read(MAIN_CPP)
    top_grip = between(main, "float* topHeightOwner = dockBandHeightOwner", "float* bottomHeightOwner = dockBandHeightOwner")
    bottom_grip = between(main, "float* bottomHeightOwner = dockBandHeightOwner", 'HorizontalSplitter("##BottomDockSplitter"')
    for grip, side in ((top_grip, "Top"), (bottom_grip, "Bottom")):
        assert "aura::ui::dock::DockBandMinimum(" in grip
        assert f"g_dockLayout.RegionRoot(aura::ui::dock::DockSide::{side}), viewport->DpiScale).height" in grip


def test_native_scrollbars_use_independent_region_visibility_gates():
    header = read(STYLE_HEADER)
    source = read(STYLE_SOURCE)
    main = "\n".join(read(path) for path in (MAIN_CPP, *MAIN_SPLIT_SOURCES))
    theme = read(THEME_CPP)
    behavior = read(BEHAVIOR)

    assert "inline constexpr double kTransientScrollbarIdleSeconds = 3.0" in header
    assert "class TransientScrollbarController" in header
    assert "class TransientScrollbarStyleScope" in header
    assert "PushTransientScrollbarColors" in header
    assert "GetWindowScrollbarRect" in source
    assert "GetWindowScrollbarID" in source
    assert "MouseWheelH" in source

    assert read(SCROLLBAR_HOST_CPP).count("TransientScrollbarController transientScrollbarController") == 1
    assert "TransientScrollbarStyleScope transientScrollbarStyle" not in main
    assert "BeginTransientScrollbarChild" in main
    assert "BeginTransientScrollbarTable" in main
    assert "ImGui::BeginChild(" not in main
    dock_content = between(main, "const auto beginDockContentViewport", "auto renderFunctionDockedModule")
    assert "ImGui::SetNextWindowContentSize" in dock_content
    assert "flags &= ~(ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)" in dock_content
    assert "BeginTransientScrollbarChild(childId, bodySize, false, flags);" in dock_content
    similar = between(main, '"similar-sounds", "##IndependentSimilarSoundsContent"', "ImGui::EndChild();")
    assert "ImGuiWindowFlags_NoBackground" in similar
    assert "ImGuiWindowFlags_NoScrollWithMouse" not in similar
    assert "ImGui::BeginTable(" not in main
    assert "ImGui::Begin(" not in main
    assert "ImGui::BeginPopup(" not in main
    assert "ImGui::BeginPopupModal(" not in main
    assert "ImGui::BeginCombo(" not in main
    assert main.count("PushTransientScrollbarColors") >= 4
    assert "PushTransientScrollbarColors" in read(FILE_INFO_CPP)
    assert "PushTransientScrollbarColors" in theme

    for slot in (
        "ImGuiCol_ScrollbarBg",
        "ImGuiCol_ScrollbarGrab",
        "ImGuiCol_ScrollbarGrabHovered",
        "ImGuiCol_ScrollbarGrabActive",
    ):
        assert f"ImGui::PushStyleColor({slot}" not in main
        assert f"pushColor({slot}" not in theme

    theme_test = between(
        behavior,
        "add_executable(TestThemeColors",
        "add_test(NAME TestThemeColors",
    )
    assert "src/ui/CoreWorkspaceStyle.cpp" in theme_test

    assert '"##BrowserRelatedPathsBox"' in between(main, 'ExplorerSource BrowserExplorerSource()', 'ExplorerSource DatabaseExplorerSource()')
    assert '"##RelatedPathsBox"' in between(main, 'ExplorerSource DatabaseExplorerSource()', 'void RenderRelatedPathsExplorerPane(')
    related_pane = between(main, 'void RenderRelatedPathsExplorerPane(', 'renderRows();')
    assert re.search(r'BeginTransientScrollbarChild\(\s*childId,', related_pane)
    assert "BeginTransientScrollbarTable(resultsTableName," in main
    assert "reportInteraction(ImGui::GetTime())" not in main

    vertical_splitter = vertical_splitter_source()
    assert "TransientScrollbarController" not in vertical_splitter
    assert "reportInteraction" not in vertical_splitter
    assert "DrawThreeDotSplitterGrip" in vertical_splitter
    assert "ImGuiCol_SliderGrab" in main


def test_browser_cover_column_width_keeps_localized_header_visible():
    main = read(MAIN_CPP)
    cover_column = between(
        main,
        "if (state.settings.showCoverColumn)",
        'ImGui::TableSetupColumn(u8"LUFS"',
    )

    assert "const float coverHeaderMinW" in cover_column
    assert "ImGui::CalcTextSize(L(Col_Cover)).x" in cover_column
    assert "fileTableStyle.CellPadding.x * 2.0f" in cover_column
    assert "ImGui::GetFontSize()" in cover_column
    assert "const float coverColW = coverColumnCount ? (std::max)(" in cover_column
    assert "static_cast<float>(state.settings.rowHeight) + kCoverColumnExtra" in cover_column
    assert "coverHeaderMinW" in cover_column
    assert "ImGuiTableColumnFlags_NoResize" in cover_column


def test_browser_mini_waveform_texture_keeps_cpu_pixel_clarity():
    cache = read(MINI_WAVE_CACHE_CPP)
    texture_upload = between(
        cache,
        "bool EnsureMiniWaveTextureLoaded(",
        "void ProcessPendingMiniWaveTextures(",
    )

    assert "GL_TEXTURE_MIN_FILTER, GL_NEAREST" in texture_upload
    assert "GL_TEXTURE_MAG_FILTER, GL_NEAREST" in texture_upload
    assert "GL_TEXTURE_MIN_FILTER, GL_LINEAR" not in texture_upload
    assert "GL_TEXTURE_MAG_FILTER, GL_LINEAR" not in texture_upload


def test_browser_mini_waveform_texture_replacement_keeps_old_frame_visible():
    cache = read(MINI_WAVE_CACHE_CPP)
    texture_upload = between(
        cache,
        "bool EnsureMiniWaveTextureLoaded(",
        "void ProcessPendingMiniWaveTextures(",
    )

    mismatch = between(
        texture_upload,
        "auto cacheIt = g_miniWaveTextureCache.find(filePath);",
        "if (filePath.empty()",
    )
    assert "staleTexture" in mismatch
    assert "scheduleFrontCoalescedByPath" in mismatch
    assert "outTex = staleTexture" in mismatch
    assert "return true" in mismatch
    assert "DeleteMiniWaveTexture(cacheIt->second.textureId)" not in mismatch

    upload = texture_upload[texture_upload.index("glGenTextures"):]
    assert upload.index("glTexImage2D") < upload.index("DeleteMiniWaveTexture")


def test_playlist_quickbar_blank_space_is_not_an_invisible_hide_button():
    main = read(MAIN_CPP)
    quickbar = between(
        read(PLAYLIST_QUICK_BAR_CPP),
        "void RenderPlaylistQuickBar(AppState& state, float height)",
        "void RenderPlaylistQuickBarRestoreStrip(AppState& state, float height)",
    )

    assert 'InvisibleButton("##PlaylistQuickHide"' not in quickbar
    assert "hideP0(-10000.0f, -10000.0f)" not in quickbar
    assert 'MenuItem(playlistQuickBarMenuLabel)' in main
    assert "SetPlaylistQuickBarVisible(state, !state.settings.showPlaylistQuickBar)" in main


def test_primary_search_has_a_static_theme_focus_ring_across_the_capsule():
    controls = read(MAIN_CPP.parent / "ui" / "ToolbarSearchControls.h")
    ring = between(controls, "if (result.focused)", "const auto iconSurface")

    assert "draw->AddRect(" in ring
    assert "GetClipRectMin()" in ring and "GetClipRectMax()" in ring
    assert "start.x - outset" in ring and "end.x + outset" in ring
    assert "ImGui::GetColorU32(palette.focus)" in ring
    assert "GetTime" not in ring and "sinf" not in ring


def test_primary_search_shares_the_results_left_edge():
    main = read(MAIN_CPP)
    layout = between(main, "const float leftDockColumnWidth", "// Right Column - File Info")

    assert "const float resultsHomeLeftScreenX" in layout
    assert "ImVec2(resultsHomeLeftScreenX, searchY)" in layout
    assert "ImVec2(resultsHomeLeftScreenX, dockContentTop)" in layout
    assert "historySlotWidth" not in layout


def test_database_tabs_restore_scroll_after_table_extent_is_known():
    main = read(MAIN_CPP)
    table = between(
        main,
        "if (BeginTransientScrollbarTable(resultsTableName,",
        'ImGui::EndTable();',
    )

    restore_pos = table.index("if (!state.listTabs.empty() && state.currentTab().restoreScrollY)")
    assert restore_pos > table.index("// UX #109: Empty state")
    restore = table[restore_pos:]
    assert "const float requestedScrollY" in restore
    assert "ImGui::GetScrollMaxY()" in restore
    assert "ImGui::SetScrollY(targetScrollY)" in restore
    assert "std::abs(observedScrollY - targetScrollY) <= 0.5f" in restore
    assert "state.currentTab().restoreScrollY = false" in restore

    pre_rows = table[:table.index("ImGuiListClipper clipper;")]
    assert "restoreScrollY = false" not in pre_rows


def test_loop_and_normalize_are_low_priority_footer_mode_buttons():
    main = read(MAIN_CPP)

    transport = between(
        main,
        "// Professional Transport Controls (DAW-style)",
        "// 1. Prepare footer text + lane geometry.",
    )
    footer = between(
        main,
        "// 1. Prepare footer text + lane geometry.",
        "// Sync legacy L/R aggregates",
    )

    # The high-visibility transport row no longer owns duplicate controls.
    assert 'InvisibleButton("##NormBadge"' not in transport
    assert 'SquareLedButton("##RegionLoop"' not in transport

    # Both low-frequency modes share the existing footer mode-button language.
    assert 'MiniModeBtn("##MLoop"' in footer
    assert 'ImGui::InvisibleButton("##MNormalize"' in footer
    assert '"waveform.footer.loop"' in footer
    assert '"waveform.footer.normalize"' in footer
    assert "auditionTransportView.setLoopAndRearmRegion(!auditionSnapshot.regionLoopEnabled)" in footer
    assert "state.settings.loudnessNormEnabled = !state.settings.loudnessNormEnabled" in footer
    assert "MarkSettingsDirty(state)" in footer
    assert "loopOn ? L(Loop_On) : L(Loop_Off)" in footer
    assert "L(Main_LoudnessNormFmtTip)" in footer

    # The shared geometry reserves three mode slots (shuffle, listening, loop) plus the
    # spectral-color toggle paired with the Loudness label button.
    assert "footerPairW = footerMiniModeW + footerMiniModeGap + footerLoudnessBtnW" in footer
    assert "3.0f * (footerMiniModeW + footerMiniModeGap) + footerPairW" in footer


def test_pitch_mode_toggle_reserves_its_full_bottom_tail():
    main = read(MAIN_CPP)
    pitch_column = between(
        main,
        "// PITCH WHEEL (left side of waveform, Premium MIDI style)",
        "// Waveform display with region selection",
    )

    assert "const float pitchModeTopOffset = pitchModeHeight + 8.0f;" in pitch_column
    assert "const float pitchModeHeight = std::max(14.0f, waveFooterTextHeight);" in pitch_column
    assert "2.0f * unitWidth + 12.0f, readoutWidth + 8.0f" in pitch_column
    assert "pwHeight + pitchModeTopOffset - 2.0f" in pitch_column
    assert (
        "const float pitchColumnTailHeight = pitchModeTopOffset + pitchModeHeight;"
        in pitch_column
    )
    assert (
        "const float pitchWheelHeight = std::max(24.0f, panelAvailH - "
        "std::max(waveFileNameBarHeight, pitchColumnTailHeight));"
        in pitch_column
    )
    assert "float pwHeight = pitchWheelHeight;" in pitch_column
    assert "const float segY = pwY + pwHeight + pitchModeTopOffset;" in pitch_column
    assert "const float segH = pitchModeHeight;" in pitch_column


def test_album_grid_keeps_the_artist_inside_each_card():
    main = MAIN_CPP.read_text(encoding="utf-8")
    title = main.index("ImGui::TextUnformatted(titleText_);")
    artist = main.index("ImGui::TextUnformatted(alb_.albumArtist.empty()", title)
    assert "ImGui::SetCursorPosX(cx_);" in main[title:artist]
    assert "ImGui::PopClipRect();" not in main[title:artist]
    header = main[main.index("const char* sortLabels[]"):title]
    assert "aura::ui::FitAlbumGrid(" in header
    for field in ("headerHeight", "sortWidth", "infoHeight"):
        assert f"albumLayout.{field}" in header


def test_ai_model_actions_wrap_instead_of_disappearing():
    model = between(read(MAIN_CPP), 'const char* modelNames[] = { "tiny"', 'Platform::OpenInFileManager(modelDir);')
    assert "FittedActionButtonSize(L(AI_ModelDirLink))" in model
    assert "ScanDialogNextAction(modelComboWidth);" in model
    assert model.index("ScanDialogNextAction(actionWidth);") < model.index("ActionButton(modelButtonLabel)")
    assert model.index("ScanDialogNextAction(linkWidth);") < model.index("SmallActionButton(L(AI_ModelDirLink)")
    assert "remainingWidth < linkWidth" not in model


def test_shortcuts_allow_a_separate_hint_and_wrapped_restore_action():
    editor = between(read(MAIN_CPP), "// Shortcuts dialog", "// Table of shortcuts")
    assert 'TextWrapped("%s", L(Main_ShortcutsHint))' in editor
    assert "for (const char* name : presetNames)" in editor
    assert "comboWidth + labelWidth + gap + restoreWidth" in editor
    assert "actionX >= ImGui::GetItemRectMax().x + gap" in editor
    assert "ScanDialogNextAction(restoreWidth);" in editor


def test_slash_commands_take_precedence_over_the_search_tooltip():
    source = read(MAIN_CPP)
    search = between(source, "const float kHistoryButtonWidth", "const float searchAndHistoryRightX")
    assert '!ImGui::IsPopupOpen(kCmdMenuPopupId) && HarkenSearch::BeginTooltip()' in search
    popup = between(source, "// CMD_MENU popup", "// Render suggestion popup")
    assert "BeginTransientScrollbarPopup(kCmdMenuPopupId, flags)" in popup
    assert "commandWidth(cmd->description)" in popup and "commandWidth(cmd->syntaxHint)" in popup
    assert "std::max(22.0f, ImGui::GetTextLineHeight() + 4.0f)" in popup
    assert "acceptCommandBySelected();" in popup


def test_clip_controls_in_real_imgui_frames(tmp_path):
    """Build the actual main.cpp layout statements without launching the application.

    The three rows live inside a single large UI function. Keep the sizing, wrapping,
    placement and popup guards verbatim. Stop at click handlers so this test cannot
    download a model, change a preset or open a folder.
    """
    import subprocess
    import sys

    source = read(MAIN_CPP)
    model = between(source, 'const char* modelNames[] = { "tiny"', 'Platform::OpenInFileManager(modelDir);')
    editor = between(source, "// Shortcuts dialog", "// Table of shortcuts")
    search = between(source, "const float kHistoryButtonWidth", "const float searchAndHistoryRightX")
    popup = between(source, "// CMD_MENU popup", "// Render suggestion popup")

    def emit(name, body):
        (tmp_path / f"{name}.inc").write_text(body, encoding="utf-8")

    folder_toolbar = between(source, "void RenderFolderTreeExplorerToolbar(", "// Flat folder-search results")
    for marker, probe in (
        ("    const auto palette =", "    const int searchVertices = ImGui::GetWindowDrawList()->VtxBuffer.Size;"),
        ("#if ARIS_PREVIEW_ISOLATION", "    SidebarItem(0, searchVertices);"),
        ("    if (HoveredForHelp())", "    SidebarItem(1);"),
        ("    if (ImGui::IsItemHovered(", "    SidebarItem(2);"),
    ):
        assert folder_toolbar.count(marker) == 1
        folder_toolbar = folder_toolbar.replace(marker, probe + "\n" + marker)
    emit("folder_toolbar", folder_toolbar)

    browser_search_node = between(
        read(FOLDER_TREE_CPP), "static void RenderBrowserSystemFolderSearchNode(",
        "static void RenderBrowserSystemFolderSearchTree(")
    emit("browser_search_reveal", between(
        browser_search_node, "ImGui::ScrollToItem(", ";") + ";\n")

    progress_ui = read(ROOT / "src" / "LibraryTaskProgressUi.cpp")
    emit("helpers", between(progress_ui, "void ScanDialogNextAction(float width) {", "\n}") + "\n}\n" +
         between(source, "static const char* GetAIModelSizeLabel(", "\n}") + "\n}\n")
    emit("model", between(model, "ImGui::AlignTextToFramePadding();", "const bool downloading =") +
         'Item("model title");\n' +
         between(model, "const char* status =", "const float linkWidth =") +
         'Item("model status");\n' +
         between(model, "const float linkWidth =", "if (ImGui::Combo(") +
         between(model, 'ImGui::Combo("##AIModelSelect"', ") {") + ";\nImGui::EndDisabled();\n")
    emit("download", between(model, "char modelButtonLabel[", "if (aura::ui::ActionButton("))
    emit("directory", between(model, "ScanDialogNextAction(linkWidth);", "if (aura::ui::SmallActionButton("))
    emit("shortcut_size", between(editor, "const float shortcutWidth =", "BeginTransientScrollbarWindow("))
    emit("shortcut_hint", between(editor, "ImGui::TextWrapped(", "// F-027:"))
    emit("shortcut_row", between(editor, "static int currentPreset =", "if (ImGui::Combo(") +
         between(editor, "ImGui::Combo(L(Main_PresetSchemeCombo)", ") {") + ";\n")
    emit("restore", between(editor, "ScanDialogNextAction(restoreWidth);", "if (aura::ui::ActionButton("))
    emit("help", between(search, "if (HoveredForHelp())", "ImGui::PushTextWrapPos(") + "return true; }}\n")
    # Intercept each text draw at the position chosen by the popup, before clipping.
    emit("popup", between(popup, "ImGuiWindowFlags flags =", "ImGui::EndPopup();")
         .replace("dl->AddText(", "CheckColumn(dl, ") +
         "ImGui::EndPopup(); }\n" + between(popup, "ImGui::PopStyleColor(2);", "} else if (ImGui::IsPopupOpen"))

    subprocess.run([sys.executable, ROOT / "tools/generate_localization.py",
                    "--ledger", ROOT / "locale/harken.ui.strings.json",
                    "--generate", "--output-dir", tmp_path], check=True)
    (tmp_path / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.16)
project(ClipLayout LANGUAGES CXX)
set(imgui "${root}/thirdparty/imgui")
add_executable(layout "${root}/tests/clip_layout_probe.cpp"
    "${root}/src/Localization.cpp" "${root}/src/SearchCommands.cpp"
    "${imgui}/imgui.cpp" "${imgui}/imgui_draw.cpp" "${imgui}/imgui_widgets.cpp" "${imgui}/imgui_tables.cpp")
target_compile_features(layout PRIVATE cxx_std_17)
target_compile_definitions(layout PRIVATE IMGUI_ENABLE_TEST_ENGINE)
target_include_directories(layout PRIVATE . "${root}/src" "${imgui}")
if(MSVC)
    target_compile_options(layout PRIVATE /utf-8)
endif()
enable_testing()
add_test(NAME clip_layout COMMAND layout WORKING_DIRECTORY "${root}")
""", encoding="utf-8")
    subprocess.run(["cmake", "-S", ".", "-B", "build", f"-Droot:PATH={ROOT}"], cwd=tmp_path, check=True)
    subprocess.run(["cmake", "--build", "build", "--config", "Debug", "--parallel", "4"],
                   cwd=tmp_path, check=True)
    subprocess.run(["ctest", "-C", "Debug", "-V", "--no-tests=error"], cwd=tmp_path / "build", check=True)
