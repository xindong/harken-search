from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(relative: str) -> str:
    return (ROOT / relative).read_text(encoding="utf-8")


def test_four_function_windows_have_embeddable_content_entrypoints():
    module_ui = read("src/ModuleUI.cpp")
    header = read("src/ModuleUI.h")
    main = read("src/main.cpp")
    for name in (
        "RenderUCSBrowserContent",
        "RenderTagBrowserContent",
        "RenderTransferDialogContent",
        "RenderWorkflowDialogContent",
    ):
        assert f"void {name}(AppState& state)" in module_ui
        assert f"void {name}(AppState& state)" in header
        assert name in main
    module_dialogs = module_ui[module_ui.index("void RenderModuleDialogs"):]
    for name in (
        "RenderUCSBrowserContent(state)",
        "RenderTagBrowserContent(state)",
        "RenderTransferDialogContent(state)",
        "RenderWorkflowDialogContent(state)",
    ):
        assert name not in module_dialogs


def test_function_window_states_are_persisted_and_have_dock_ids():
    app_state = read("src/AppState.h")
    main = read("src/main.cpp")
    settings_store = read("src/AppSettingsStore.cpp")
    windows_main = read("src/WindowsMain.cpp")
    layout = read("src/DockLayout.h")
    for field in (
        "panelUCSBrowser",
        "panelTagBrowser",
        "panelWorkflow",
        "panelTransfer",
    ):
        assert field in app_state
        assert f'loadPanel("{field}"' in settings_store
        assert f'savePanel("{field}"' in settings_store
    for module_id in (
        "mod-ucs-browser",
        "mod-tag-browser",
        "mod-workflow",
        "mod-transfer",
    ):
        assert f'"{module_id}"' in main
    assert 'id.find("mod-") == 0' in layout
    assert 'cmd == "function_window"' in windows_main


def test_clip_track_window_uses_the_function_window_shell():
    track_view = read("src/clippackage/TrackView.cpp")
    header = read("src/clippackage/TrackView.h")
    app_state = read("src/AppState.h")
    main = read("src/main.cpp")
    settings_store = read("src/AppSettingsStore.cpp")
    windows_main = read("src/WindowsMain.cpp")
    tab_groups = read("src/DockTabGroups.h")
    assert "void RenderTrackWindowContent(AppState& state)" in track_view
    assert "void RenderTrackWindowContent(AppState& state)" in header
    # The shared shell owns the window; the body must not open one of its own.
    assert "ImGui::Begin(" not in track_view
    assert "BeginTransientScrollbarWindow" not in track_view
    # Event waveforms are drawn by the renderer the result lists use.
    assert "DrawMiniWaveform(" in track_view
    assert "panelClipTracks" in app_state
    assert 'loadPanel("panelClipTracks"' in settings_store
    assert 'savePanel("panelClipTracks"' in settings_store
    assert 'renderFunctionDockedModule(leaf, "mod-clip-tracks"' in main
    assert 'renderFunctionFloatingWindow("mod-clip-tracks"' in main
    assert 'id == "mod-clip-tracks"' in tab_groups
    assert 'module == "clip-tracks"' in windows_main


def test_clip_track_body_stays_inside_the_shared_shell():
    main = read("src/main.cpp")
    floating = main.split("auto beginFilterStyleFloatingWindow", 1)[1].split(
        "const auto beginDockContentViewport", 1
    )[0]
    docked = main.split("const auto renderDockedToolBody", 1)[1].split(
        "const auto renderFloatingToolBody", 1
    )[0]
    assert '"mod-clip-tracks"' not in floating
    assert '"mod-clip-tracks"' not in docked
    assert "beginSharedDockWindowHost(" in floating
    assert "shell.innerPad" in docked


def test_clip_track_typography_uses_shared_roles_and_omits_the_export_hint():
    source = read("src/clippackage/TrackView.cpp")
    menu = source.split("void DrawDraftMenuBar(", 1)[1].split("void DrawCheckMark(", 1)[0]
    ruler = source.split("// Ruler, frozen at the top.", 1)[1].split("// Track headers", 1)[0]
    export = source.split("void DrawDraftExport(", 1)[1].split("void DraftFollowEdit(", 1)[0]
    assert "MenuTextScope" in menu
    assert "ReadingTextScope" in ruler
    assert "GetUIFontMono()" in ruler
    assert "CalcTextSize(mark)" in ruler
    assert "ReadingTextScope" in export
    assert 'ImGui::TextWrapped("%s", L(ClipDraft_ReaperDropHint))' not in export
