"""macOS drags sound files out of the lists to Finder and other apps, like Windows.

BUG-20261221-MAC-LIST-DRAG-OUT: the result list, the file browser and Similar
Sounds all hand their files to the shared StartFileDrag(), but the gate
kExternalFileDragAvailable was false on macOS and StartFileDrag() only had a
Windows body, so nothing could be dragged out of those three places on a Mac.

The fix keeps one shared path: the same three entry points, the same
processing-aware transfer (BuildTransferPayloadForPaths / StartRegionDrag),
and a macOS branch in StartFileDrag() that hands every file to the existing
AppKit drag in macos_app_host.mm. These checks pin that wiring down; the real
drag to Finder is listed in docs/behavior/manual-acceptance-checklist.md.
"""

import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
MAIN = ROOT / "src/main.cpp"
TRANSFER = ROOT / "src/AudioTransferExport.cpp"
MAC_HOST = ROOT / "src/platform/macos_app_host.mm"
SIMILAR = ROOT / "src/SimilarSoundsWindow.cpp"


def main_source():
    return MAIN.read_text(encoding="utf-8")


def mac_host():
    return MAC_HOST.read_text(encoding="utf-8")


def between(text, start, end):
    if start not in text:
        raise AssertionError(f"missing: {start}")
    tail = text[text.index(start):]
    if end not in tail:
        raise AssertionError(f"missing end marker after {start!r}: {end}")
    return tail[:tail.index(end)]


def preprocessor_guard_for(text, needle):
    """Return the nearest #if/#ifdef/#elif line that opens the block holding needle."""
    head = text[:text.index(needle)]
    lines = [line.strip() for line in head.splitlines()]
    depth = 0
    for line in reversed(lines):
        if line.startswith("#endif"):
            depth += 1
        elif line.startswith(("#if", "#elif", "#else")):
            if depth == 0:
                return line
            if line.startswith("#if"):
                depth -= 1
    return ""


def start_file_drag_body():
    return between(main_source(),
                   "bool StartFileDrag(const std::vector<std::string>& files, const DragCardOrigin* origin",
                   "\n// 主波形区域在屏幕上的位置")


def apple_branch_of_start_file_drag():
    body = start_file_drag_body()
    return between(body, "#elif defined(__APPLE__)", "\n#else")


def search_row_drag():
    return between(main_source(), "int dbItemId = i + 10000;", "// 延迟单选解决")


def browser_row_drag():
    return between(main_source(), "// Drag support - use Windows OLE DoDragDrop", "// 文件浏览器：延迟单选解决")


class ExternalDragGate(unittest.TestCase):
    def test_external_file_drag_is_available_on_macos(self):
        text = main_source()
        enabled = "static constexpr bool kExternalFileDragAvailable = true;"
        self.assertIn(enabled, text)
        guard = preprocessor_guard_for(text, enabled)
        self.assertIn("__APPLE__", guard,
                      "kExternalFileDragAvailable must be true on macOS so the list, "
                      "browser and Similar Sounds drags run")
        self.assertIn("_WIN32", guard, "Windows must keep external file drag")

    def test_waveform_top_band_drag_stays_windows_only(self):
        # Out of scope for this card: the macOS waveform keeps its own region drag.
        text = main_source()
        # The second, unused waveform renderer was removed, so only one place is left.
        self.assertEqual(text.count("dawTopZone = kWaveformTopZoneDragAvailable && isTop15;"), 1)
        region = (ROOT / "src" / "WaveformRegionInteraction.cpp").read_text(encoding="utf-8")
        self.assertNotIn("dawTopZone = kExternalFileDragAvailable", text + region)
        on = "static constexpr bool kWaveformTopZoneDragAvailable = true;"
        self.assertEqual(preprocessor_guard_for(text, on), "#ifdef _WIN32")


class ThreeEntriesReachTheSharedDrag(unittest.TestCase):
    def test_result_list_row_drags_every_selected_file(self):
        text = main_source()
        gate = text[:text.index("int dbItemId = i + 10000;")].rsplit("\n", 2)[-2]
        self.assertIn("if (kExternalFileDragAvailable && ImGui::IsItemActive())", gate)
        self.assertNotIn("_WIN32", preprocessor_guard_for(text, "int dbItemId = i + 10000;"))
        self.assertNotIn("__APPLE__", preprocessor_guard_for(text, "int dbItemId = i + 10000;"))
        row = search_row_drag()
        self.assertIn("for (int idx : state.selectedIndicesSet)", row)
        self.assertIn("rawPaths.push_back(state.searchResults[idx].filePath)", row)
        self.assertIn("BuildTransferPayloadForPaths(", row)
        self.assertIn("StartFileDrag(files, &dragOrigin)", row)
        self.assertIn("StartRegionDrag(state.audioEngine", row,
                      "single file with a region or adjustments must still drag the processed file")

    def test_file_browser_row_drags_every_selected_file(self):
        row = browser_row_drag()
        gate = "if (kExternalFileDragAvailable && !entry.isDirectory && ImGui::IsItemActive())"
        self.assertIn(gate, row)
        self.assertNotIn("_WIN32", preprocessor_guard_for(main_source(), gate))
        self.assertIn("for (int idx : state.browserSelectedIndicesSet)", row)
        self.assertIn("rawPaths.push_back(entries[idx].fullPath)", row)
        self.assertIn("BuildTransferPayloadForPaths(", row)
        self.assertIn("StartFileDrag(files, &dragOrigin)", row)
        self.assertIn("StartRegionDrag(state.audioEngine", row)

    def test_similar_sounds_row_uses_the_shared_drag(self):
        self.assertIn("StartAudioFileDrag(state, row.filePath);", SIMILAR.read_text(encoding="utf-8"))
        helper = between(main_source(),
                         "void StartAudioFileDrag(AppState& state, const std::string& filePath) {",
                         "\nvoid StartOriginalWaveDrag")
        self.assertIn("if (!kExternalFileDragAvailable) return;", helper)
        self.assertIn("StartFileDrag(files, &dragOrigin);", helper)


class MacBranchOfTheSharedDrag(unittest.TestCase):
    def test_start_file_drag_has_a_macos_body(self):
        body = start_file_drag_body()
        self.assertIn("#ifdef _WIN32", body)
        self.assertIn("DoDragDrop(", body, "Windows drag must stay as it was")
        self.assertIn("#elif defined(__APPLE__)", body,
                      "StartFileDrag() does nothing on macOS without its own branch")

    def test_macos_branch_hands_over_every_file(self):
        branch = apple_branch_of_start_file_drag()
        self.assertIn("StartMacAudioFileDrags(files, card)", branch,
                      "all prepared files must go into one macOS drag (multi-select)")
        self.assertNotIn("files.front()", branch)
        self.assertNotIn("files[0]", branch)
        self.assertIn("bool StartMacAudioFileDrags(const std::vector<std::string>& paths, const HarkenSearch::AudioDragCard::CardSpec& card);", main_source())

    def test_macos_branch_keeps_selection_and_does_not_audition_on_release(self):
        branch = apple_branch_of_start_file_drag()
        # One attempt per press: rows call this every frame while AppKit drags.
        self.assertIn("if (files.empty() || g_isDragging || g_dragInitiated) return false;", branch)
        self.assertLess(branch.index("g_dragInitiated = true;"), branch.index("StartMacAudioFileDrags(files, card)"))
        ok = branch[branch.index("StartMacAudioFileDrags(files, card)"):]
        # Releasing the row keeps the release from clicking it (selection/audition).
        self.assertIn("ImGui::ClearActiveID();", ok)
        # g_dragInitiated (set before the attempt, cleared on release) cancels the
        # deferred single-select, so the multi-selection stays. g_dragCompleted is
        # left alone: nothing on macOS clears it before the next file-row press,
        # and it would block folder clicks in the browser.
        self.assertNotIn("g_dragCompleted = true;", branch)
        self.assertIn("MaybePausePlaybackOnInScopeDragStart();", ok)
        # The macOS host never counts this down; setting it would block in-app drags.
        self.assertNotIn("g_suppressImGuiDragTooltipFrames =", branch)
        self.assertIn("L(Misc_DragFailed)", branch)

    def test_processed_single_file_drag_is_one_attempt_per_press_on_macos(self):
        region = between(main_source(),
                         "void StartRegionDrag(AudioEngine& engine, float regionFadeInNorm",
                         "\n// Single-arg entry")
        self.assertLess(region.index("if (g_dragInitiated) return;"), region.index("PrepareCurrentAudioForTransfer("))
        self.assertLess(region.index("ExtractExactMonoEnvelope(files.front()"), region.index("StartFileDrag(files, &regionOrigin)"))
        self.assertNotIn("g_dragCompleted = true;", region)


class SharedTransferPaths(unittest.TestCase):
    def test_backslash_paths_are_windows_only(self):
        # The shared payload builder fed "\\Users\\..." paths to AppKit, so every
        # macOS drag (and Send to DAW) pointed at a file that does not exist.
        builder = between(TRANSFER.read_text(encoding="utf-8"),
                          "bool BuildTransferPayloadForPaths(AudioEngine& engine,",
                          "\nstd::vector<std::string> BuildBrowserTransferSourcePaths")
        swap = "std::replace(normalizedPath.begin(), normalizedPath.end(), '/', '\\\\');"
        self.assertIn(swap, builder)
        self.assertEqual(preprocessor_guard_for(builder, swap), "#ifdef _WIN32")


class MacHostDragsSeveralFiles(unittest.TestCase):
    def test_host_exposes_a_multi_file_drag(self):
        host = mac_host()
        fn = between(host, "bool StartMacAudioFileDrags(", "\n}\n")
        self.assertIn("StartMacFileDrag(paths, false, {}, &card)", fn)
        self.assertIn("StartMacFileDrag({path}, reaperTransfer, std::move(transfer))", host)

    def test_shared_card_uses_real_peaks_and_existing_delay(self):
        source = main_source()
        self.assertEqual(source.count("MakeAudioDragCard(files, origin)"), 2)
        card = between(source, "CardSpec MakeAudioDragCard(", "\n}\n")
        self.assertIn("TryGetCachedDragPeaks(files[0]", card)
        self.assertIn("origin->peaks", card)
        self.assertIn("g_hideWindowOnDrag ? g_hideWindowOnDragDelayMs : 0", apple_branch_of_start_file_drag())
        host = mac_host()
        self.assertIn("MacAudioDragImage(*card, urls.firstObject)", host)
        self.assertIn("NSDraggingFormationNone", host)
        self.assertIn("NSRunLoopCommonModes", host)
        end = between(host, "endedAtPoint:(NSPoint)point", "\n}\n")
        self.assertIn("[_dragHideTimer invalidate]", end)
        self.assertIn("operation == NSDragOperationNone && _hiddenByDrag", end)
        self.assertIn("[self.window deminiaturize:nil]", end)
        self.assertIn("operation != NSDragOperationNone && _hideDuringDrag", end)

    def test_every_path_becomes_one_dragging_item(self):
        host = mac_host()
        start = between(host, "static bool StartMacFileDrag(const std::vector<std::string>& paths,", "\n}\n")
        self.assertRegex(start, r"for \(const auto& path : paths\)")
        self.assertIn("[urls addObject:[NSURL fileURLWithPath:filename]]", start)
        view = between(host, "- (BOOL)startFileDrag:(NSArray<NSURL*>*)urls forReaper:(BOOL)forReaper\n"
                             "                     event:(NSEvent*)event transfer:(std::shared_ptr<const void>)transfer card:(const AudioCard*)card {",
                       "\n}\n")
        self.assertRegex(view, r"for \(NSUInteger i = 0; i < urls\.count; \+\+i\)")
        self.assertIn("[items addObject:item];", view)
        self.assertIn("beginDraggingSessionWithItems:items", view)
        self.assertNotIn("beginDraggingSessionWithItems:@[item]", view)
        # The REAPER clip drop still carries exactly one item.
        self.assertIn("if (forReaper && urls.count != 1) return NO;", view)

    def test_drag_starts_even_when_the_current_event_moved_on(self):
        # Independent QA: with Finder in front, the first drag of a processed row
        # never started (3/3) because NSApp.currentEvent was no longer the drag
        # by the time the copy had rendered. While the button is down, a drag
        # event in our window stands in.
        host = mac_host()
        helper = between(host, "static NSEvent* MacFileDragEvent(NSView** outView) {", "\n}\n")
        self.assertIn("NSEvent.pressedMouseButtons & 1", helper)
        self.assertIn("mouseEventWithType:NSEventTypeLeftMouseDragged", helper)
        self.assertIn("mouseLocationOutsideOfEventStream", helper)
        self.assertIn("[view isKindOfClass:[HarkenAppOpenGLView class]]", helper)
        start = between(host, "static bool StartMacFileDrag(const std::vector<std::string>& paths,", "\n}\n")
        self.assertIn("MacFileDragEvent(&view)", start)
        self.assertNotIn("event.type != NSEventTypeLeftMouseDragged", start)

    def test_drag_end_reports_where_the_mouse_was_released(self):
        ended = between(mac_host(), "- (void)draggingSession:(NSDraggingSession*)session endedAtPoint:", "\n}\n")
        self.assertIn("AddMousePosEvent(", ended)
        self.assertLess(ended.index("AddMousePosEvent("), ended.index("AddMouseButtonEvent(ImGuiMouseButton_Left, false)"))
        self.assertIn("ImGui_ImplOSX_DesktopPoint(point.x, point.y)", ended)
        self.assertIn("AddMousePosEvent(desktop.x, desktop.y)", ended)


if __name__ == "__main__":
    unittest.main()
