import pathlib
import unittest


HOST = pathlib.Path(__file__).resolve().parents[1] / "src/platform/macos_app_host.mm"


class MacosHostLibraryWatcherContract(unittest.TestCase):
    def test_library_watch_runs_after_switch_pump_before_render(self):
        frame = HOST.read_text(encoding="utf-8").split("- (void)renderFrame {", 1)[1]
        self.assertRegex(
            frame,
            r"(?s)RefreshSearchResults\(state, true\);.*?"
            r"PumpDatabaseSwitchIfPending\(state\);.*?"
            r"if \(!state\.dbSwitchInProgress && !state\.isScanning\.load\(\) &&\s*"
            r"watcherNow - state\.lastWatcherRefreshTime >= 1\.0\) \{\s*"
            r"state\.lastWatcherRefreshTime = watcherNow;\s*"
            r"state\.database\.refreshFileSystemWatcher\(\);.*?RenderUI\(state\);",
        )

    def test_pending_audio_load_is_processed_before_playback(self):
        frame = HOST.read_text(encoding="utf-8").split("- (void)renderFrame {", 1)[1]
        self.assertRegex(
            frame,
            r"(?s)if \(state\.audioEngine\.pumpLoadFileIfPending\(\)\) \{.*?"
            r"OnAudioLoadPumped\(state\);\s*state\.audioEngine\.playIfLoadReady\(\);",
        )

    def test_watcher_stops_before_state_is_released(self):
        shutdown = HOST.read_text(encoding="utf-8").split(
            "- (void)applicationWillTerminate:", 1
        )[1]
        self.assertRegex(
            shutdown,
            r"(?s)WaitForDatabaseSwitchThread\(\);.*?"
            r"_appState->database\.stopFileSystemWatcher\(\);.*?_appState\.reset\(\);",
        )
