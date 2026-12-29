"""Keep preset changes deferred until both hosts have finished submitting widgets."""
from pathlib import Path
import re

SRC = Path(__file__).resolve().parents[1] / "src"


def code(path):
    text = (SRC / path).read_text(encoding="utf-8")
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)


def test_hosts_consume_preset_target_once_between_settings_and_playback():
    for path, start in (("platform/macos_app_host.mm", "- (void)renderFrame {"),
                        ("WindowsMain.cpp", "while (running)")):
        frame = code(path).split(start, 1)[1].split("\n}", 1)[0]
        consume = "ProcessPendingProductModeToggle(state);"
        assert frame.count(consume) == 1, path
        steps = ["RenderUI(state);", "FlushSettingsDirty(state);", consume,
                 "harken::frame::RunBackgroundWorkAfterUi(state"]
        assert "UpdateContinuousPlayback(state);" not in frame
        assert frame.count(steps[-1]) == 1, path
        positions = [frame.index(step) for step in steps]
        assert positions == sorted(positions), path
    after_ui = code("AppFrameLoop.cpp").split("void RunBackgroundWorkAfterUi(", 1)[1].split("\n}", 1)[0]
    assert after_ui.count("UpdateContinuousPlayback(state);") == 1


def test_wheel_and_drag_queue_the_shared_mapping_without_switching_mid_frame():
    main = code("ProductModePresetDial.cpp")
    dial = main.split("bool RenderPresetDial(AppState& state) {", 1)[1].split("\n}", 1)[0]
    assert "selectPreset(snapIdx);" in dial
    assert "selectPreset(newIdx);" in dial
    assert "QueueProductModeSyncForPreset(state, index);" in dial
    assert "ApplyDeferredProductModeChange(" not in dial
    assert "ProcessPendingProductModeToggle(" not in dial
    assert 'ProductEdition::hasFeature("music_analysis")' in main
    assert re.search(r"#ifdef __APPLE__\s+static constexpr bool kSyncModeOnPresetSelection = true;"
                     r"\s+#else\s+static constexpr bool kSyncModeOnPresetSelection = false;", main)


def test_album_grid_does_not_restore_a_cursor_beyond_the_last_item():
    main = code("main.cpp")
    overlay = main.split('ImGui::InvisibleButton("##TabPresetBtn"', 1)[1].split("if (tpClk)", 1)[0]
    assert "if (!albumTabActive) ImGui::SetCursorScreenPos(tpSavedCursor);" in overlay


def test_mode_change_keeps_drawn_waveforms_alive_until_all_windows_render():
    change = code("ProductModePresetDial.cpp").split("void ApplyDeferredProductModeChange(", 1)[1].split("\n}", 1)[0]
    assert "DeleteMiniWaveTexture(" not in change
    assert change.index("g_deferredMiniWaveTextureDeletes.Queue(") < change.index("g_miniWaveTextureCache.clear()")
    for path in ("platform/macos_app_host.mm", "WindowsMain.cpp"):
        frame = code(path).split("ProcessPendingProductModeToggle(state);", 1)[1]
        flush = frame.index("FlushDeferredMiniWaveTextureDeletes();")
        assert frame.index("ImGui_ImplOpenGL3_RenderDrawData(") < flush
        assert frame.index("ImGui::RenderPlatformWindowsDefault();") < flush
