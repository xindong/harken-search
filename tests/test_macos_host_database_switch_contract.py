import pathlib
import re
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
HOST = ROOT / "src/platform/macos_app_host.mm"
WINDOWS_HOST = ROOT / "src/WindowsMain.cpp"
FRAME_LOOP = ROOT / "src/AppFrameLoop.cpp"


def shared_step(name):
    source = FRAME_LOOP.read_text(encoding="utf-8")
    return source.split(name, 1)[1].split("\n}\n", 1)[0]


class MacosHostDatabaseSwitchContract(unittest.TestCase):
    def test_first_library_uses_one_selection_policy_even_for_empty_libraries(self):
        main = (ROOT / "src/DatabaseSwitch.cpp").read_text(encoding="utf-8")
        host = HOST.read_text(encoding="utf-8")
        windows = WINDOWS_HOST.read_text(encoding="utf-8")
        self.assertIn("_reopenLibrary = ResolveStartupDatabaseSelectionForMount(", host)
        self.assertIn("ResolveStartupDatabaseSelectionForMount(state, dbPathUtf8)", windows)
        policy = main.split("bool ResolveStartupDatabaseSelectionForMount(", 1)[1].split("\n}", 1)[0]
        self.assertLess(policy.index("state.currentDbPathUtf8"), policy.index("state.recentDbPathsUtf8"))
        self.assertIn("IsDatabaseLibrarySelectable", policy)
        self.assertNotIn("getFileCount", policy)
        self.assertIn("RequireStartupDatabaseSetup(state);", policy)
        setup = main.split("void RequireStartupDatabaseSetup(", 1)[1].split("\n}", 1)[0]
        self.assertIn("state.startupNeedsDatabaseSetup = true;", setup)
        self.assertIn("FirstRunNoDatabase", setup)
        self.assertIn("MissingConfiguredDatabase", setup)
        self.assertIn("state.currentDbPathUtf8.clear();", setup)
        self.assertRegex(main, r"state\.currentDbPathUtf8 = pendingPath;\s*state\.startupNeedsDatabaseSetup = false;")

    def test_startup_failure_and_scan_requests_cannot_bypass_first_library(self):
        host = HOST.read_text(encoding="utf-8")
        startup = host.split("- (void)advanceStartupAfterPresent {", 1)[1].split(
            "case StartupPhase::PrepareLibrary:", 1)[0]
        self.assertIn("RequireStartupDatabaseSetup(state);", startup)
        self.assertIn("BeginStartupDatabaseSwitch(state, state.currentDbPathUtf8)", startup)
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        switch = (ROOT / "src/DatabaseSwitch.cpp").read_text(encoding="utf-8")
        recovery = switch.split("void PumpDatabaseSwitchIfPending(AppState& state) {", 1)[1].split("\n}", 1)[0]
        self.assertIn("restored = state.database.openReadOnly(oldPath);", recovery)
        self.assertIn("restored = state.database.open(oldPath, true);", recovery)
        self.assertRegex(recovery, r"if \(!restored\) \{\s*state\.database\.close\(\);\s*"
                         r"RequireStartupDatabaseSetup\(state\);")
        self.assertLess(recovery.index("if (!restored)"), recovery.index("if (!oldPath.empty() && state.database.isOpen())"))
        # The Windows-only prompt must never compete with Mac library setup.
        player = main.split("// F-034: one-time", 1)
        self.assertTrue(player[0].rstrip().endswith("#ifdef _WIN32"))
        block = player[1].split("#endif", 1)[0]
        self.assertIn("if (!state.settings.defaultPlayerPrompted &&", block)
        self.assertIn("!IsRegisteredAsDefault()", block)
        self.assertIn("SetAsDefaultPlayer();", block)
        self.assertIn("aura::ui::EndAlertDialog();", block)
        scan = main.split("// Scan folder dialog", 1)[1].split("ImGui::OpenPopup(scanView", 1)[0]
        self.assertRegex(scan, r"if \(state\.showScanDialog && state\.startupNeedsDatabaseSetup\) \{\s*"
                         r"state\.showScanDialog = false;\s*state\.scanDialogAutoStart = false;")
        self.assertIn("ImGui::OpenPopup(L(Dlg_NewDB));", main)

    def test_both_hosts_run_shared_steps_once_in_the_same_order(self):
        steps = (
            "harken::frame::PumpDeferredSearchAfterSwitch(",
            "harken::frame::PumpLibraryWork(",
            "harken::frame::PumpAudioLoad(",
            "harken::frame::PumpAfterAudioLoad(",
            "harken::frame::PumpScanResults(",
            "harken::frame::ConsumeCoverRefreshSignals(",
            "harken::frame::FinishCoverRefresh(",
            "harken::frame::BeginUiFrame(",
        )
        for path, entry in ((HOST, "- (void)renderFrame {"), (WINDOWS_HOST, "int WINAPI WinMain(")):
            with self.subTest(host=path.name):
                source = path.read_text(encoding="utf-8").split(entry, 1)[1]
                for step in steps:
                    self.assertEqual(source.count(step), 1, step)
                positions = [source.index(step) for step in steps]
                self.assertEqual(positions, sorted(positions))
                post_ui = "harken::frame::RunBackgroundWorkAfterUi("
                self.assertEqual(source.count(post_ui), 1)
                self.assertGreater(source.index("RenderUI(state);", positions[-1]), positions[-1])
                self.assertLess(source.index("RenderUI(state);", positions[-1]), source.index(post_ui))
                self.assertLess(source.index(post_ui), source.index("ImGui::Render();", source.index(post_ui)))

    def test_open_gl_view_leaves_keyboard_focus_to_text_responder(self):
        host = HOST.read_text(encoding="utf-8")
        view = host.split("@implementation HarkenAppOpenGLView", 1)[1].split("@end", 1)[0]
        self.assertRegex(view, r"acceptsFirstResponder\s*\{\s*return NO;")

    def test_database_switch_completion_and_settling_precede_shared_ui(self):
        host = HOST.read_text(encoding="utf-8")
        frame = host.split("- (void)renderFrame {", 1)[1].split("ImGui::Render();", 1)[0]
        self.assertNotIn("--state.dbSwitchSettleFramesRemaining;", frame)
        self.assertRegex(
            re.sub(r"\s+", " ", frame),
            r"if \(state\.dbSwitchNeedsRefresh\) UpdateDatabaseWindowTitle\(self\.window, state\); "
            r"harken::frame::PumpDeferredSearchAfterSwitch\(state\); "
            r"harken::frame::PumpLibraryWork\(state, false\); "
            r".*harken::frame::BeginUiFrame\(state\); .*RenderUI\(state\);",
        )
        self.assertRegex(
            re.sub(r"\s+", " ", shared_step("void PumpDeferredSearchAfterSwitch(AppState& state) {")),
            r"if \(state\.dbSwitchNeedsRefresh\) \{ "
            r"state\.dbSwitchNeedsRefresh = false; "
            r"RefreshSearchResults\(state, true\); \}",
        )
        self.assertRegex(
            re.sub(r"\s+", " ", shared_step("void PumpLibraryWork(AppState& state, bool ingestMode) {")),
            r"PumpFolderSubtreeRemoval\(state\); PumpDatabaseSwitchIfPending\(state\);",
        )
        begin = shared_step("void BeginUiFrame(AppState& state) {")
        self.assertEqual(begin.count("--state.dbSwitchSettleFramesRemaining;"), 1)

    def test_reopening_and_switching_update_the_native_library_title(self):
        host = HOST.read_text(encoding="utf-8")
        startup = host.split("- (void)advanceStartupAfterPresent {", 1)[1].split(
            "case StartupPhase::WaitForResults:", 1)[0]
        self.assertRegex(startup, r"if \(state\.dbSwitchNeedsRefresh\) \{\s*"
                         r"state\.dbSwitchNeedsRefresh = false;\s*"
                         r"UpdateDatabaseWindowTitle\(self\.window, state\);")
        self.assertIn("BuildDatabaseWindowTitleUtf8(state.currentDbPathUtf8, state.database.getFileCount())", host)
        self.assertIn("[window setTitle:", host)

    def test_native_titles_consume_committed_library_totals_on_both_hosts(self):
        for host, entry, setter in (
            (HOST, "- (void)renderFrame {", "[self.window setTitle:"),
            (WINDOWS_HOST, "int WINAPI WinMain(", "SetWindowTextW(hwnd,"),
        ):
            with self.subTest(host=host.name):
                frame = host.read_text(encoding="utf-8").split(entry, 1)[1]
                after_ui = frame.split("harken::frame::RunBackgroundWorkAfterUi(", 1)[1]
                before_present = after_ui.split("ImGui::Render();", 1)[0]
                self.assertIn("harken::frame::ConsumeDatabaseWindowTitle(state)", before_present)
                self.assertIn(setter, before_present)

    def test_scan_title_is_independent_of_folder_filters_and_dialog_lifetime(self):
        scan = shared_step("void PumpScanResults(AppState& state) {")
        commit = scan.split("if (state.scanDataCommitted.load())", 1)[1]
        self.assertIn("state.databaseWindowTitle.request();", commit.split("if (state.viewMode", 1)[0])
        finish = scan.split("state.needsDatabaseRefresh.exchange(false)", 1)[1]
        self.assertIn("state.databaseWindowTitle.request();", finish)
        update = shared_step("ConsumeDatabaseWindowTitle(AppState& state) {")
        self.assertIn("state.dbSwitchInProgress || !state.database.isOpen()", update)
        self.assertIn("state.database.dataRevision()", update)
        self.assertIn("state.needsDatabaseRefresh.load()", update)
        self.assertNotIn("state.totalFileCount", update)
        self.assertNotIn("state.scanProgress", update)

    def test_folder_removal_notifies_the_title_and_old_readers_cannot_cross_libraries(self):
        database = (ROOT / "src/Database.cpp").read_text(encoding="utf-8")
        removal = database.split("Database::removeFolderSubtreeFromLibraryOnWorker(", 1)[1].split("\n}", 1)[0]
        self.assertRegex(removal, r"if \(result.status == FolderSubtreeRemovalStatus::Removed\) \{\s*"
                                  r"bumpDataRevision\(\);")
        main = (ROOT / "src/DatabaseSwitch.cpp").read_text(encoding="utf-8")
        invalidate = main.index('state.titleStatistics->SetDatabase("", -1);')
        reset = main.index("state.databaseWindowTitle = {};", invalidate)
        self.assertLess(reset, main.index("g_databaseSwitchWorkerRuntime.Start(", invalidate))
        shutdown = shared_step("void ShutdownLibraryAndAudio(")
        self.assertLess(shutdown.index("state.titleStatistics->CancelAndWait();"),
                        shutdown.index("state.database.close();"))

    def test_workers_stop_before_app_state_is_destroyed(self):
        host = HOST.read_text(encoding="utf-8")
        shutdown = host.split("- (void)applicationWillTerminate:", 1)[1].split("\n}", 1)[0]
        host_steps = (
            "[self.renderTimer invalidate];",
            "self.renderTimer = nil;",
            "harken::frame::ShutdownBackgroundWork(*_appState, logShutdownStage);",
            "harken::frame::ShutdownLibraryAndAudio(*_appState, logShutdownStage);",
            "ImGui::DestroyContext();",
            "_appState.reset();",
        )
        positions = [shutdown.index(step) for step in host_steps]
        self.assertEqual(positions, sorted(positions))

        background = shared_step("void ShutdownBackgroundWork(AppState& state, ShutdownTrace trace) {")
        worker_steps = (
            "WaitForDatabaseSwitchThread();",
            "state.requestCancelScanTask();",
            "state.scanThread.join();",
            "state.joinRetiredScanThreads();",
            "state.musicAnalyzer.stop();",
            "WaitForFramePrewarm();",
            "ShutdownSelectedWaveformRebuild();",
            "state.waveformWorker.stop();",
            "state.searchWorker.stop();",
            "aura::GlobalBackfillWorkerPool().stop();",
            "state.database.stopFileSystemWatcher();",
        )
        positions = [background.index(step) for step in worker_steps]
        self.assertEqual(positions, sorted(positions), "Shutdown operations ran out of order")

    def test_scan_completion_requeries_before_rendering_the_database(self):
        host = HOST.read_text(encoding="utf-8")
        frame = host.split("- (void)renderFrame {", 1)[1].split("ImGui::Render();", 1)[0]
        self.assertRegex(
            re.sub(r"\s+", " ", frame),
            r"harken::frame::PumpLibraryWork\(state, false\); .*"
            r"harken::frame::PumpScanResults\(state\); .*RenderUI\(state\);",
        )
        self.assertNotIn("needsDatabaseRefresh", frame, "macOS must use the shared scan finish")
        scan = re.sub(r"\s+", " ", shared_step("void PumpScanResults(AppState& state) {"))
        self.assertRegex(
            scan,
            r"const bool scanPopupOpen = ImGui::IsPopupOpen\(L\(Dlg_ScanFolder\)\); .*"
            r"if \(!scanPopupOpen && !state\.dbSwitchInProgress && !state\.isScanning\.load\(\) && "
            r"state\.needsDatabaseRefresh\.exchange\(false\)\) \{ "
            r"state\.invalidateCoverWallAfterDatabaseContentChange\(\); .*"
            r"state\.database\.rebuildFolderIndex\(\); .*"
            r"state\.viewMode = ViewMode::Database; .*"
            r"RefreshSearchResults\(state, true\);",
        )
