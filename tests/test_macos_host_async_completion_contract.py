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


def windows_shutdown():
    source = WINDOWS_MAIN.read_text(encoding="utf-8")
    return source.split('logShutdownStage("CoverTaskThreadJoinEnd");', 1)[1].split(
        'logShutdownStage("SettingsSaveBegin");', 1)[0]


FRAME_PUMPS = (
    "PumpFolderSubtreeRemoval(state);",
    "PumpDatabaseSwitchIfPending(state);",
    "PumpInitRandomSamplingPoolIfPending(state);",
)


class MacosHostAsyncCompletionContract(unittest.TestCase):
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

    def test_exit_drains_library_jobs_and_audio_in_windows_order(self):
        windows_steps = (
            "state.backfillQueue.onDbClosing(state.backfillDbGeneration);",
            "state.folderRemoval.Wait();",
            "state.metadataBatch.RequestCancel();",
            "state.metadataBatch.Join();",
            "state.database.close();",
            "aura::cover_cache::FlushPersistence();",
            "state.audioEngine.shutdown();",
            "CoverModule::ClearAllCoverCaches();",
        )
        windows = windows_shutdown()
        self.assertEqual(ordered_positions(windows, windows_steps),
                         sorted(ordered_positions(windows, windows_steps)))

        shutdown = mac_shutdown()
        mac_steps = (
            "_appState->database.stopFileSystemWatcher();",
            "CoverModule::ShutdownCoverWallPrecache();",
            "_appState->backfillQueue.onDbClosing(_appState->backfillDbGeneration);",
            "_appState->folderRemoval.Wait();",
            "_appState->metadataBatch.RequestCancel();",
            "_appState->metadataBatch.Join();",
            "_appState->database.close();",
            "aura::cover_cache::FlushPersistence();",
            "_appState->audioEngine.shutdown();",
            "CoverModule::ClearAllCoverCaches();",
            "_appState.reset();",
        )
        positions = ordered_positions(shutdown, mac_steps)
        self.assertEqual(positions, sorted(positions), "macOS exit steps ran out of Windows order")
        host = MAC_HOST.read_text(encoding="utf-8")
        self.assertIn('#include "CoverKeyCachePersistenceWorkflow.h"', host)

    def test_library_teardown_is_inside_the_app_state_guard(self):
        without_comments = re.sub(r"//[^\n]*", "", mac_shutdown())
        shutdown = re.sub(r"\s+", " ", without_comments)
        self.assertRegex(
            shutdown,
            r"if \(_appState\) \{ _appState->backfillQueue\.onDbClosing\(",
            "macOS exit must only drain library jobs when application state exists",
        )


if __name__ == "__main__":
    unittest.main()
