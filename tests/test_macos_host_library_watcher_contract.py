import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
HOST = ROOT / "src/platform/macos_app_host.mm"
FRAME_LOOP = ROOT / "src/AppFrameLoop.cpp"


class MacosHostLibraryWatcherContract(unittest.TestCase):
    def test_library_watch_runs_after_switch_pump_before_render(self):
        frame = HOST.read_text(encoding="utf-8").split("- (void)renderFrame {", 1)[1]
        self.assertRegex(
            frame,
            r"(?s)harken::frame::PumpDeferredSearchAfterSwitch\(state\);.*?"
            r"harken::frame::PumpLibraryWork\(state, false\);.*?RenderUI\(state\);",
        )
        self.assertRegex(
            FRAME_LOOP.read_text(encoding="utf-8"),
            r"(?s)PumpDatabaseSwitchIfPending\(state\);.*?"
            r"if \(!ingestMode && !state\.dbSwitchInProgress && !state\.isScanning\.load\(\) &&\s*"
            r"state\.database\.ucsIndexStartupState\(\) == Database::UcsIndexStartupState::Ready &&\s*"
            r"watcherNow - state\.lastWatcherRefreshTime >= 1\.0\) \{\s*"
            r"state\.lastWatcherRefreshTime = watcherNow;\s*"
            r"state\.database\.refreshFileSystemWatcher\(\);",
        )

    def test_pending_audio_load_is_processed_before_playback(self):
        frame = HOST.read_text(encoding="utf-8").split("- (void)renderFrame {", 1)[1]
        self.assertRegex(
            frame, r"(?s)if \(!harken::frame::PumpAudioLoad\(state\)\) \{\s*"
            r"aura::ui::PumpAudioLoadFailure\(state\);\s*\}.*?RenderUI\(state\);"
        )
        self.assertRegex(
            FRAME_LOOP.read_text(encoding="utf-8"),
            r"(?s)if \(!state\.audioEngine\.pumpLoadFileIfPending\(\)\) return false;.*?"
            r"OnAudioLoadPumped\(state\);.*?state\.audioEngine\.playIfLoadReady\(\);",
        )

    def test_watcher_stops_before_state_is_released(self):
        shutdown = HOST.read_text(encoding="utf-8").split(
            "- (void)applicationWillTerminate:", 1
        )[1]
        self.assertRegex(
            shutdown,
            r"(?s)harken::frame::ShutdownBackgroundWork\(\*_appState, logShutdownStage\);"
            r".*?_appState\.reset\(\);",
        )
        shared = FRAME_LOOP.read_text(encoding="utf-8").split("void ShutdownBackgroundWork(", 1)[1]
        self.assertRegex(
            shared,
            r"(?s)WaitForDatabaseSwitchThread\(\);.*?state\.database\.stopFileSystemWatcher\(\);",
        )
