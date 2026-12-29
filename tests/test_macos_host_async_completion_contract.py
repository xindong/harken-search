"""The macOS host must finish the background work it starts, like Windows does.

Folder removal, the random-audition pool and the Mini waveform texture
cleanup all start work that only completes when the host calls a shared
function from its frame loop, and library jobs must be drained before the
database closes at exit. The shared code lives in main.cpp; each host has its
own loop, so a missing call silently leaves the job "running" forever on one
platform (BUG-20261221-MAC-ACTIONS-NEVER-FINISH).

These checks compare the macOS host against the Windows host so the two keep
the same steps in the same order. Since REQ-20261221-SHARED-FRAME-LOOP both
hosts call the same frame steps from src/AppFrameLoop.cpp, so the order is
checked there and each host must call that shared step.
"""

import pathlib
import re
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
MAC_HOST = ROOT / "src/platform/macos_app_host.mm"
WINDOWS_MAIN = ROOT / "src/WindowsMain.cpp"
WINDOWS_HEADER = ROOT / "src/WindowsMain.h"
FRAME_LOOP = ROOT / "src/AppFrameLoop.cpp"


def ordered_positions(text, steps):
    positions = []
    for step in steps:
        if step not in text:
            raise AssertionError(f"missing step: {step}")
        positions.append(text.index(step))
    return positions


def mac_frame():
    host = MAC_HOST.read_text(encoding="utf-8")
    return host.split("- (void)renderFrame {", 1)[1].split("\n}\n", 1)[0]


def mac_shutdown():
    host = MAC_HOST.read_text(encoding="utf-8")
    return host.split("- (void)applicationWillTerminate:", 1)[1].split("\n}\n", 1)[0]


def windows_frame_pumps():
    source = WINDOWS_MAIN.read_text(encoding="utf-8")
    return source.split('DevTools_BeginFramePhase("PreRender.AsyncPumps");', 1)[1].split(
        "RenderUI(state", 1)[0]


def shared_library_work():
    source = FRAME_LOOP.read_text(encoding="utf-8")
    return source.split("void PumpLibraryWork(AppState& state, bool ingestMode) {", 1)[1].split(
        "\n}\n", 1)[0]


FRAME_PUMPS = (
    "PumpFolderSubtreeRemoval(state);",
    "PumpDatabaseSwitchIfPending(state);",
    "PumpInitRandomSamplingPoolIfPending(state);",
)


class MacosHostAsyncCompletionContract(unittest.TestCase):
    def test_metadata_prompt_runs_after_the_shared_ui_on_both_hosts(self):
        steps = ("RenderUI(state);", "GuardInfoMetadataContext(state);",
                 "RenderInfoMetadataLeavePrompt(state);")
        mac = mac_frame()
        windows = WINDOWS_MAIN.read_text(encoding="utf-8")
        self.assertIn('#include "FileInfoPanel.h"', MAC_HOST.read_text(encoding="utf-8"))
        for host in (mac, windows):
            positions = ordered_positions(host, steps)
            self.assertEqual(positions, sorted(positions))
        submitted = mac.split("if (submitUI) {", 1)[1].split("} else {", 1)[0]
        for step in steps:
            self.assertEqual(submitted.count(step), 1)
            self.assertEqual(mac.count(step), 1)
        self.assertLess(mac.index(steps[-1]), mac.index("FlushSettingsDirty(state);"))
        self.assertLess(mac.index(steps[-1]), mac.index("ImGui::Render();"))

    def test_metadata_leave_finishes_the_dialog_after_async_save(self):
        source = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        prompt = source.split("void RenderInfoMetadataLeavePrompt(", 1)[1].split(
            "void RenderFileInfoPanelTabContents(", 1)[0]
        closing = prompt.split("if (!state.infoEditSession.awaitingChoice) {", 1)[1].split("}", 1)[0]
        self.assertLess(closing.index("ImGui::Dummy("), closing.index("ImGui::CloseCurrentPopup();"))
        cancel = source.split("static void CancelInfoMetadataLeave(", 1)[1].split("\n}", 1)[0]
        self.assertIn("state.infoEditAfterLeave = {};", cancel)
        self.assertIn("row.id == state.metadataEditFileId", cancel)
        self.assertNotIn("FinishInfoMetadataLeave(", cancel)
        self.assertNotIn("SaveInfoMetadataDraft(", cancel)

    def test_mac_defers_result_tab_switch_until_metadata_choice(self):
        source = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        switch = source.split("if (!pendingSelectionForAnotherTab && state.activeTabIndex != ti)", 1)[1].split(
            "state.listTabs[ti].lastActivatedAt", 1)[0]
        steps = ["#ifdef __APPLE__", "RequestInfoMetadataLeave(state,", "targetId = tab.id",
                 "state.listTabs[i].id == targetId", "state.pendingTabSelectionIndex = i;",
                 "state.pendingTabSelectionIndex = state.activeTabIndex;", "else", "#endif",
                 "state.activateTab(ti, ImGui::GetTime())"]
        positions = [switch.index(step) for step in steps]
        self.assertEqual(positions, sorted(positions))

    def test_folder_removal_and_random_pool_complete_before_shared_ui(self):
        # Windows is the reference order: folder removal result, database
        # switch result, then the random pool built for the current results.
        shared = shared_library_work()
        self.assertEqual(ordered_positions(shared, FRAME_PUMPS),
                         sorted(ordered_positions(shared, FRAME_PUMPS)))
        for pump in FRAME_PUMPS:
            self.assertEqual(shared.count(pump), 1, f"shared library work must call {pump} once")

        windows = windows_frame_pumps()
        self.assertEqual(windows.count("harken::frame::PumpLibraryWork(state, s_isIngestMode);"), 1)
        frame = mac_frame().split("RenderUI(state);", 1)
        self.assertEqual(len(frame), 2, "macOS frame no longer renders the shared UI")
        before_ui = frame[0]
        self.assertEqual(before_ui.count("harken::frame::PumpLibraryWork(state, false);"), 1,
                         "macOS frame must run the shared library work once before RenderUI")
        for pump in FRAME_PUMPS:
            self.assertNotIn(pump, before_ui, f"macOS frame must not keep its own copy of {pump}")

    def test_folder_removal_pump_is_shared_with_the_macos_host(self):
        header = WINDOWS_HEADER.read_text(encoding="utf-8")
        self.assertTrue("void PumpFolderSubtreeRemoval(AppState& state);" in header,
                        "WindowsMain.h must declare PumpFolderSubtreeRemoval for the macOS host")

    def test_replaced_mini_waveform_textures_are_released_every_frame(self):
        frame = mac_frame()
        self.assertIn("FlushDeferredMiniWaveTextureDeletes();", frame)
        # Textures may only be deleted once this frame's draw data no longer
        # references them, and while the GL context is still current.
        self.assertLess(frame.index("ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());"),
                        frame.index("FlushDeferredMiniWaveTextureDeletes();"))
        self.assertLess(frame.index("makeCurrentContext"),
                        frame.index("FlushDeferredMiniWaveTextureDeletes();"))
        host = MAC_HOST.read_text(encoding="utf-8")
        self.assertIn('#include "ModuleUI.h"', host)

    def test_both_hosts_use_the_shared_windows_shutdown_order(self):
        windows = WINDOWS_MAIN.read_text(encoding="utf-8").split("    // Cleanup", 1)[1]
        windows_steps = (
            "harken::frame::ShutdownBackgroundWork(state, logShutdownStage);",
            'logShutdownStage("CoverTaskThreadJoinEnd");',
            "harken::frame::ShutdownLibraryAndAudio(state, logShutdownStage, stopQaScan);",
        )
        positions = ordered_positions(windows, windows_steps)
        self.assertEqual(positions, sorted(positions))

        shutdown = mac_shutdown()
        positions = ordered_positions(shutdown, (
            "makeCurrentContext",
            "harken::frame::ShutdownBackgroundWork(*_appState, logShutdownStage);",
            "harken::frame::ShutdownLibraryAndAudio(*_appState, logShutdownStage);",
            "ImGui_ImplOpenGL3_Shutdown();",
            "_appState.reset();",
        ))
        self.assertEqual(positions, sorted(positions))

        shared = FRAME_LOOP.read_text(encoding="utf-8").split("void ShutdownLibraryAndAudio(", 1)[1]
        positions = ordered_positions(shared, (
            "CoverModule::ShutdownCoverWallPrecache();",
            "aura::ui::ShutdownRelinkWorkflow(state);",
            "state.backfillQueue.onDbClosing(state.backfillDbGeneration);",
            "state.folderRemoval.Wait();",
            "state.metadataBatch.RequestCancel();",
            "state.metadataBatch.Join();",
            "state.database.close();",
            "aura::cover_cache::FlushPersistence();",
            "state.audioEngine.shutdown();",
            "CoverModule::ClearAllCoverCaches();",
        ))
        self.assertEqual(positions, sorted(positions))

    def test_library_teardown_is_inside_the_app_state_guard(self):
        without_comments = re.sub(r"//[^\n]*", "", mac_shutdown())
        shutdown = re.sub(r"\s+", " ", without_comments)
        self.assertRegex(
            shutdown,
            r"if \(_appState\) \{ .*harken::frame::ShutdownLibraryAndAudio\(\*_appState, logShutdownStage\); .*\} else \{",
            "macOS exit must only drain library jobs when application state exists",
        )


def test_normal_mac_startup_owns_and_registers_the_desktop_memory_budget():
    host = MAC_HOST.read_text(encoding="utf-8")
    startup = host.split("- (void)applicationDidFinishLaunching:", 1)[1]
    startup = startup.split("- (void)applicationWillTerminate:", 1)[0]
    steps = [
        "_appState = std::make_unique<AppState>()",
        "_desktopMemoryBudget = MemoryBudget::CreateForDesktop()",
        "_appState->memoryBudget = _desktopMemoryBudget.get()",
        "CoverModule::SetMemoryBudget(_appState->memoryBudget)",
        "LoadAudioSettingsEarly",
    ]
    assert ordered_positions(startup, steps) == sorted(ordered_positions(startup, steps))
    shutdown = host.split("- (void)applicationWillTerminate:", 1)[1]
    steps = [
        "ShutdownLibraryAndAudio",
        "CoverModule::SetMemoryBudget(nullptr)",
        "_appState.reset()",
        "_desktopMemoryBudget.reset()",
    ]
    assert ordered_positions(shutdown, steps) == sorted(ordered_positions(shutdown, steps))
    assert "MemoryBudget::CreateForDesktop().release()" in WINDOWS_MAIN.read_text(encoding="utf-8")


if __name__ == "__main__":
    unittest.main()
