import pathlib
import re
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
HOST = ROOT / "src/platform/macos_app_host.mm"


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
            r"RefreshSearchResults\(state, true\); \} "
            r"PumpDatabaseSwitchIfPending\(state\); "
            r"if \(state\.dbSwitchSettleFramesRemaining > 0\) \{ "
            r"--state\.dbSwitchSettleFramesRemaining; \} .*RenderUI\(state\);",
        )

    def test_database_and_cover_workers_stop_before_app_state_is_destroyed(self):
        host = HOST.read_text(encoding="utf-8")
        shutdown = host.split("- (void)applicationWillTerminate:", 1)[1].split("\n}", 1)[0]
        self.assertRegex(
            re.sub(r"\s+", " ", shutdown),
            r"\[self\.renderTimer invalidate\]; self\.renderTimer = nil; .*"
            r"WaitForDatabaseSwitchThread\(\); .*"
            r"aura::GlobalBackfillWorkerPool\(\)\.stop\(\); "
            r"_appState->database\.stopFileSystemWatcher\(\); .*"
            r"CoverModule::ShutdownCoverWallPrecache\(\); .*_appState\.reset\(\);",
        )

    def test_mac_database_menu_opens_an_existing_library(self):
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        database_menu = main.split("if (databaseMenuOpen) {", 1)[1]
        open_entry = database_menu.split("if (!state.recentDbPathsUtf8.empty()", 1)[0]
        self.assertIn("#if defined(_WIN32) || defined(__APPLE__)", open_entry)
        self.assertIn("MenuItem(L(File_OpenDB)", open_entry)
        self.assertIn("Platform::DatabaseDialogs::OpenDatabaseFileDialogWithInitialDirectoryUtf8", open_entry)
        self.assertIn("SwitchDatabase(state, p);", open_entry)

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
