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


def test_mac_diagnostics_tick_in_normal_frames_and_pause_if_hidden():
    host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
    frame = host.split("- (void)renderFrame {", 1)[1]
    assert "if (!visible && app.diagnosticOverlayMonitor.IsOpen())" in frame
    assert "app.diagnosticOverlayMonitor.Pause();" in frame
    assert frame.index("DevTools_TickFrame(state.settings.diagnosticMode);") < frame.index(
        "RenderUI(state);"
    )
    assert "DevTools_LogFrameFps(DiagnosticsLogger::instance().currentFps());" in frame
    assert "Platform::QueryCurrentProcessMemoryUsage();" in frame
