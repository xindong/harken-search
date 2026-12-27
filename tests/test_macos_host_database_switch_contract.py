import pathlib
import re
import unittest


HOST = pathlib.Path(__file__).resolve().parents[1] / "src/platform/macos_app_host.mm"


class MacosHostDatabaseSwitchContract(unittest.TestCase):
    def test_open_gl_view_leaves_keyboard_focus_to_text_responder(self):
        host = HOST.read_text(encoding="utf-8")
        view = host.split("@implementation HarkenAppOpenGLView", 1)[1].split("@end", 1)[0]
        self.assertRegex(view, r"acceptsFirstResponder\s*\{\s*return NO;")

    def test_database_switch_completion_and_settling_precede_shared_ui(self):
        host = HOST.read_text(encoding="utf-8")
        frame = host.split("- (void)renderFrame {", 1)[1].split("ImGui::Render();", 1)[0]
        self.assertEqual(frame.count("--state.dbSwitchSettleFramesRemaining;"), 1)
        self.assertRegex(
            re.sub(r"\s+", " ", frame),
            r"if \(state\.dbSwitchNeedsRefresh\) \{ "
            r"state\.dbSwitchNeedsRefresh = false; "
            r"UpdateDatabaseWindowTitle\(self\.window, state\); "
            r"RefreshSearchResults\(state, true\); \} "
            r"PumpFolderSubtreeRemoval\(state\); "
            r"PumpDatabaseSwitchIfPending\(state\); "
            r"if \(state\.dbSwitchSettleFramesRemaining > 0\) \{ "
            r"--state\.dbSwitchSettleFramesRemaining; \} .*RenderUI\(state\);",
        )

    def test_reopening_and_switching_update_the_native_library_title(self):
        host = HOST.read_text(encoding="utf-8")
        startup = host.split("- (void)advanceStartupAfterPresent {", 1)[1].split(
            "case StartupPhase::WaitForResults:", 1)[0]
        self.assertRegex(startup, r"if \(state\.dbSwitchNeedsRefresh\) \{\s*"
                         r"state\.dbSwitchNeedsRefresh = false;\s*"
                         r"UpdateDatabaseWindowTitle\(self\.window, state\);")
        self.assertIn("BuildDatabaseWindowTitleUtf8(state.currentDbPathUtf8, state.database.getFileCount())", host)
        self.assertIn("[window setTitle:", host)

    def test_workers_stop_before_app_state_is_destroyed(self):
        host = HOST.read_text(encoding="utf-8")
        shutdown = host.split("- (void)applicationWillTerminate:", 1)[1].split("\n}", 1)[0]
        shutdown_steps = (
            "[self.renderTimer invalidate];",
            "self.renderTimer = nil;",
            "WaitForDatabaseSwitchThread();",
            "_appState->waveformWorker.stop();",
            "_appState->searchWorker.stop();",
            "_appState->requestCancelScanTask();",
            "_appState->scanThread.join();",
            "_appState->joinRetiredScanThreads();",
            "aura::ui::ShutdownRelinkWorkflow(*_appState);",
            "aura::GlobalBackfillWorkerPool().stop();",
            "_appState->database.stopFileSystemWatcher();",
            "CoverModule::ShutdownCoverWallPrecache();",
            "CoverModule::ClearAllCoverCaches();",
            "ImGui::DestroyContext();",
            "_appState.reset();",
        )
        positions = []
        for step in shutdown_steps:
            self.assertIn(step, shutdown)
            positions.append(shutdown.index(step))
        self.assertEqual(positions, sorted(positions), "Shutdown operations ran out of order")

    def test_scan_completion_requeries_before_rendering_the_database(self):
        host = HOST.read_text(encoding="utf-8")
        frame = host.split("- (void)renderFrame {", 1)[1].split("ImGui::Render();", 1)[0]
        self.assertRegex(
            re.sub(r"\s+", " ", frame),
            r"PumpDatabaseSwitchIfPending\(state\); .*"
            r"if \(state\.needsDatabaseRefresh\.load\(\) && !state\.dbSwitchInProgress && "
            r"!state\.isScanning\.load\(\) && !ImGui::IsPopupOpen\(L\(Dlg_ScanFolder\)\) && "
            r"state\.needsDatabaseRefresh\.exchange\(false\)\) \{ "
            r"state\.invalidateCoverWallAfterDatabaseContentChange\(\); "
            r"state\.viewMode = ViewMode::Database; "
            r"RefreshSearchResults\(state, true\); \} .*RenderUI\(state\);",
        )
