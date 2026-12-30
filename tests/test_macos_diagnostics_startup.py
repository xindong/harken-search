import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def test_saved_diagnostic_mode_restores_mac_loggers_before_startup_work():
    host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
    start = host.split("- (void)applicationDidFinishLaunching:", 1)[1].split(
        "- (void)scheduleFrames:", 1
    )[0]
    load = start.index("LoadAppSettings(*_appState);")
    work = start.index("StartDesktopMusicAnalysis(")
    restore = start[load:work]
    assert "#if AURA_BUILD_DIAGNOSTICS" in restore
    assert "DevTools_SetEnabled(_appState->settings.diagnosticMode);" in restore
    assert "SetDiagnosticFileEnabled(_appState->settings.diagnosticMode);" in restore
    assert "_diagnosticModeApplied = _appState->settings.diagnosticMode;" in restore


def test_mac_diagnostics_tick_in_normal_frames_and_pause_if_hidden():
    host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
    frame = host.split("- (void)renderFrame {", 1)[1]
    assert "if (!visible && app.diagnosticOverlayMonitor.IsOpen())" in frame
    assert "app.diagnosticOverlayMonitor.Pause();" in frame
    assert "DevTools_TickFrame(" not in frame
    assert frame.index("logger.tickFrame();") < frame.index("RenderUI(state);")
    # Both logger toggles are restricted to a real settings transition.
    transition = re.search(
        r"if \(_diagnosticModeApplied != diagnosticMode\) \{\n(.*?)\n        \}",
        frame,
        re.S,
    )
    assert transition
    assert "_diagnosticModeApplied = diagnosticMode;" in transition[1]
    assert "DevTools_SetEnabled(diagnosticMode);" in transition[1]
    assert "SetDiagnosticFileEnabled(diagnosticMode);" in transition[1]
    assert "if (diagnosticMode) DiagnosticsLogger::instance().resetFrameTracking();" in transition[1]
    # On steady disabled frames, skip all sampling, including the logger clock.
    sampling = re.search(r"if \(diagnosticMode\) \{\n(.*?)\n        \}", frame, re.S)
    assert sampling
    for call in (
        "logger.tickFrame();",
        "DevTools_LogFrameFps(logger.currentFps());",
        "Platform::QueryCurrentProcessMemoryUsage();",
    ):
        assert frame.count(call) == 1
        assert call in sampling[1]


def test_info_metadata_cache_bytes_are_published_only_after_mutation():
    source = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    assignment = r"state\.infoMetadataCacheBytes\s*=\s*s_infoCache\.bytes\(\);"
    assert len(re.findall(r"state\.infoMetadataCacheBytes\s*=", source)) == 2
    guarded = r"#if AURA_BUILD_DIAGNOSTICS\s+(?://[^\n]*\n\s*)?" + assignment + r"\s+#endif"
    # Publish once after inserting the entry and finishing any capacity evictions.
    assert re.search(
        r"s_infoCache\.erase\(oldPath\);\s*}\s*" + guarded + r"\s*}",
        source,
    )
    # Publish when an expired entry is erased, never on the cache-hit branch.
    assert re.search(
        r"else\s*{\s*s_infoCache\.erase\(cacheIt\);\s*" + guarded + r"\s*}",
        source,
    )
