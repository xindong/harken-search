"""The standalone decoder used to pass while the app omitted the workers."""
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / "src"


def test_desktop_hosts_start_the_same_analyzer_and_mac_joins_before_teardown():
    mac = (SRC / "platform/macos_app_host.mm").read_text(encoding="utf8")
    win = (SRC / "WindowsMain.cpp").read_text(encoding="utf8")
    assert win.count("StartDesktopMusicAnalysis(state.musicAnalyzer);") == 1
    start = "StartDesktopMusicAnalysis(_appState->musicAnalyzer);"
    assert mac.count(start) == 1
    assert mac.index("LoadAppSettings(*_appState);") < mac.index(start)
    stop = mac.index("harken::frame::ShutdownBackgroundWork(*_appState,")
    assert mac.index(start) < stop < mac.index("harken::frame::ShutdownLibraryAndAudio(*_appState,")
    shared = (SRC / "AppFrameLoop.cpp").read_text(encoding="utf8")
    assert shared.index("void ShutdownBackgroundWork(") < shared.index("state.musicAnalyzer.stop();") < shared.index("void ShutdownLibraryAndAudio(") < shared.index("state.audioEngine.shutdown();")


def test_key_results_do_not_use_the_bpm_bubble_or_cross_libraries():
    main = (SRC / "main.cpp").read_text(encoding="utf8")
    action = main.split("ImGui::MenuItem(keyLabel.c_str())", 1)[1].split("state.musicAnalyzer.submit(req);", 1)[0]
    assert "state.keyOnlyGeneration = gen;" in action and "req.runKey" in action
    port = main.split("class AppSingleMusicAnalysisResultPort", 1)[1].split("private:", 1)[0]
    assert port.index("state_.keyOnlyGeneration == state_.bpmGeneration") < port.index("if (update.applyBpm)")
    assert "++state_.musicKeyRevision;" in port
    switch = (SRC / "DatabaseSwitch.cpp").read_text(encoding="utf8").split("SwitchDatabaseStart: from=", 1)[1].split("state.clearPendingWaveforms();", 1)[0]
    assert "++state.bpmGeneration;" in switch and "state.musicAnalyzer.cancelAll();" in switch
