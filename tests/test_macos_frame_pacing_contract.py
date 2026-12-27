"""Host wiring complements the shared timing tests in TestBackgroundIoPolicy."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAC = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
WIN = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")


class MacFramePacingContract(unittest.TestCase):
    def test_hosts_share_the_decision_and_swap_policy(self):
        for host in (MAC, WIN):
            for entry in ("Decide", "HasPendingWork", "SwapInterval"):
                self.assertIn("harken::frame::" + entry + "(", host)
        self.assertIn("const int limit = app.settings.fpsLimit;", MAC)
        self.assertIn("TimerInterval(limit, displayHz,", MAC)
        self.assertIn("[self scheduleFrames:interval]", MAC)
        self.assertNotIn("scheduledTimerWithTimeInterval:1.0 / 60.0", MAC)
        self.assertIn("NSEventTrackingRunLoopMode", MAC)

    def test_hidden_window_pumps_completions_without_presenting(self):
        frame = MAC.split("- (void)renderFrame {", 1)[1].split("\n}", 1)[0]
        for term in ("self.window.visible", "!self.window.miniaturized", "!NSApp.hidden",
                     "NSWindowOcclusionStateVisible", "visible && NSApp.active"):
            self.assertIn(term, frame)
        self.assertIn("const bool submitUI = visible || ImGui::GetPlatformIO().Viewports.Size > 1;", frame)
        pump, draw = frame.split("if (submitUI) {")
        self.assertIn("RenderUI(state);", draw.split("} else {", 1)[0])
        shared = (ROOT / "src/AppFrameLoop.cpp").read_text(encoding="utf-8")
        self.assertIn("harken::frame::PumpLibraryWork(state, false);", pump)
        self.assertIn("PumpDatabaseSwitchIfPending(state);", shared)
        self.assertIn("harken::frame::PumpAudioLoad(state)", pump)
        self.assertIn("pumpLoadFileIfPending()", shared)
        maintenance, present = draw.split("ImGui::EndFrame();")
        self.assertIn("harken::frame::RunBackgroundWorkAfterUi(state);", maintenance)
        self.assertIn("UpdateContinuousPlayback(state);", shared)
        self.assertIn("if (!visible) {", maintenance)
        self.assertIn("flushBuffer]", present)
        self.assertIn("windowDidDeminiaturize:", MAC)
        self.assertIn("[self.renderTimer setFireDate:", MAC)

    def test_hidden_frames_maintain_playback_and_scan_results_without_drawing(self):
        self.assertRegex(MAC, r"} else \{\s+PumpHiddenFrame\(state\);\s+\}")
        hidden = MAIN.split("void PumpHiddenFrame(AppState& state) {", 1)[1].split("\n}", 1)[0]
        self.assertIn("state.audioEngine.pumpRegionPlayback();", hidden)
        self.assertNotIn("RenderUI(", hidden)
        self.assertLess(hidden.index("PumpFrameResults(state);"), hidden.index("PumpFrameScanCompletion(state);"))
        results = MAIN.split("static void PumpFrameResults(AppState& state) {", 1)[1].split("\n}", 1)[0]
        self.assertLess(results.index("PumpScanWaveformBackfillQueue(state);"),
                        results.index("state.waveformWorker.pollResults("))
        scan = MAIN.split("static void PumpFrameScanCompletion(AppState& state) {", 1)[1].split("\n}", 1)[0]
        self.assertIn("RefreshScanCompletionState(state);", scan)
        for pump in ("PumpFrameResults(state);", "PumpFrameScanCompletion(state);"):
            self.assertEqual(MAIN.count(pump), 2)

    def test_current_pixels_are_staged_before_transfer_and_binding_is_restored(self):
        upload = MAIN.split("static bool StageSpectrogramPixels(", 1)[1].split(
            "static void PumpSpectrogramAsync(", 1)[0]
        positions = [upload.index(token) for token in (
            "glBufferData(GL_PIXEL_UNPACK_BUFFER", "glMapBuffer(GL_PIXEL_UNPACK_BUFFER",
            "std::memcpy(mapped, pixels, bytes)", "if (!glUnmapBuffer(",
            "glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING", "const void* source = pixels.data();",
            "StageSpectrogramPixels(pixels.data(), bytes)", "if (buffered) source = nullptr;",
            "else glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);", "glTexSubImage2D(",
            "static_cast<GLuint>(previousBuffer)")]
        self.assertEqual(positions, sorted(positions))
        self.assertIn("if (!mapped) return false;", upload)
        self.assertIn("if (pixels.size() < bytes) return;", upload)
        self.assertEqual(upload.count("glTexSubImage2D("), 1)
        shutdown = MAC.split("- (void)applicationWillTerminate:", 1)[1]
        self.assertLess(shutdown.index("makeCurrentContext]"), shutdown.index("ReleaseSpectrogramUploadBuffers();"))
        self.assertLess(shutdown.index("ReleaseSpectrogramUploadBuffers();"), shutdown.index("ImGui_ImplOpenGL3_Shutdown();"))
