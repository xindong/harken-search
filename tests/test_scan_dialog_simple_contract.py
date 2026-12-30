"""Wiring checks for the approved compact scan UI; runtime tests cover projection."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
TASK_UI = (ROOT / "src/LibraryTaskProgressUi.cpp").read_text(encoding="utf-8")
SCAN = MAIN.split("// Scan folder dialog", 1)[1].split("// New playlist dialog", 1)[0]
SETUP = SCAN.split("auto startScanForFolders", 1)[0]


def test_completion_refresh_runtime_regression_is_registered():
    cmake = (ROOT / "cmake/harken_search_behavior_tests.cmake").read_text(encoding="utf-8")
    entry = cmake.split("add_test(NAME TestScanDialogSimpleContract", 1)[1].split("aura_set_test_labels", 1)[0]
    assert "tests/test_scan_completion_refresh_runtime.py" in entry


def test_completion_refresh_publishes_final_mini_count_before_releasing_gate():
    # The final backfill can finish between the Windows and RenderUI reads.
    # Either reader may release the gate, after which neither refresh runs.
    windows = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    completion = (ROOT / "src/ScanCompletionStatus.cpp").read_text(encoding="utf-8")
    for source, signature, next_function in (
        # The last function of the file ends at its own closing brace.
        (completion, "void RefreshScanCompletionState(AppState& state)", "\n}\n"),
        (windows, "static void RefreshScanCompletionStateForQa(AppState& state)",
         "static bool BeginFolderScan"),
    ):
        refresh = source.split(signature, 1)[1].split(next_function, 1)[0]
        publish = re.search(
            r"state\.setScanMiniWaveformProgress\(\s*"
            r"waveformCompletionRequired \? counts\.miniTerminal : 0,\s*"
            r"waveformCompletionRequired \? counts\.total : 0\);",
            refresh,
        )
        assert publish is not None, signature + " leaves the last mini count stale"
        assert refresh.index("getScanForegroundCompletionCounts(scanSessionId)") < publish.start()
        assert publish.end() < refresh.index("state.scanCompletionWaveformsPending.store(")
        # Publish progress even when the pending flags have not changed yet.
        assert publish.end() < refresh.index("if (coversBefore && !coversPending)")
        assert publish.end() < refresh.index("CommitScanCompletionState")


def test_scan_dialog_removes_raw_drag_diagnostics():
    assert "state.lastDropSummary.c_str()" not in SCAN
    assert "L(Main_ClearDragInfoBtn)" not in SCAN
    assert "L(Main_ScanFolderHint)" not in SCAN


def test_scan_shell_uses_content_title_without_native_title_strip():
    assert "ImGuiWindowFlags_NoTitleBar" in SCAN
    assert "DrawScanDialogHeader" in SCAN
    assert "L(Main_ScannerTitle)" not in SCAN
    assert "ImGui::SameLine(425.0f)" not in SCAN
    assert "PlaceDialogInMainViewport(L(Dlg_ScanFolder)," in SCAN
    placement = TASK_UI.split("void PlaceDialogInMainViewport", 1)[1].split("void DrawScanSimilarityDialogs", 1)[0]
    assert "SetNextWindowViewport" in placement and "ImGui::GetMainViewport" in placement
    assert "ImGuiCond_Appearing" in placement and "std::clamp" in placement


def test_setup_and_terminal_results_are_separate_surfaces():
    assert "BuildScanDialogView" in SCAN
    assert "ScanDialogSurface::Setup" in SCAN
    assert "ScanDialogSurface::Result" in SCAN
    assert "ScanDialogSurface::Progress" in SCAN
    assert "BuildCleanupScanSnapshot" in SCAN
    assert "L(ScanUi_CleanupRemovedFmt)" in SCAN
    assert "if (scanIsCleanup) state.requestCancelScanTask()" in SCAN


def test_new_folder_request_discards_only_finished_result_and_preserves_autostart():
    before_snapshot = SCAN.split('auto scanWorkflowSnapshot', 1)[0]
    assert 'state.showScanDialog && !state.pendingScanFolders.empty()' in before_snapshot
    assert '!state.isScanning.load() && !state.scanCompletionPending.load()' in before_snapshot
    assert 'const bool autoStart = state.scanDialogAutoStart;' in before_snapshot
    assert 'ResetScanDialogResult(state);' in before_snapshot
    assert 'state.scanDialogAutoStart = autoStart;' in before_snapshot
    assert 'pendingScanFolders.clear' not in before_snapshot


def test_stop_and_result_actions_measure_text_before_deciding_same_line():
    helper = TASK_UI.split('void ScanDialogNextAction(float width)', 1)[1].split('void PlaceDialogInMainViewport', 1)[0]
    assert 'ImGui::GetWindowContentRegionMax().x' in helper
    assert 'ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right' in helper
    assert 'const char* cancelActionLabel = keepCommittedOnCancel' in SCAN
    assert 'const char* cancelReminder = keepCommittedOnCancel' in SCAN
    for size, label in (('cancelActionSize', 'cancelActionLabel'), ('rescanSize', 'rescanLabel'), ('doneSize', 'L(Done)')):
        assert f'{size} = aura::ui::FittedActionButtonSize({label},' in SCAN
        assert f'ScanDialogNextAction({size}.x);' in SCAN
        assert f'ActionButton({label}, {size},' in SCAN


def test_advanced_disclosure_contains_original_scan_options():
    assert "L(ScanUi_AdvancedOptions)" in SETUP
    for option in ("scanRecursive", "scanUpdateExisting", "scanRemoveMissing",
                   "scanWorkerThreads", "scanBuildSimilarityIndexAfterScan"):
        assert option in SETUP
    assert "L(ScanUi_AutoThreads)" in SETUP
    assert "L(Scan_FullModeHint)" not in SETUP
    assert 'if (HoveredForHelp()) HarkenSearch::SetTooltip("%s", L(Scan_FastModeHint));' in SETUP
    assert 'ImGui::TextWrapped("%s", L(Scan_FastModeHint))' not in SETUP


def test_progress_does_not_duplicate_numbers_and_preserves_waiting_phase():
    assert "%.1f f/s" not in SCAN
    assert "scanView.progressKnown" in SCAN
    assert "DrawScanWaitingBar" in SCAN
    assert "L(ScanUi_Statistics)" in SCAN


def test_speed_and_elapsed_are_visible_without_opening_statistics():
    assert "state.scanUiMetrics.Update(" in SCAN
    assert "DrawScanDialogMetrics(state.scanUiMetrics.Value(), true)" in SETUP
    result = SCAN.split("if (BeginTransientScrollbarPopupModal(scanResultPopup", 1)[1]
    assert "DrawScanDialogMetrics(state.scanUiMetrics.Value(), false)" in result
    statistics = result.split("if (ImGui::TreeNode(L(ScanUi_Statistics)))", 1)[1].split("ImGui::TreePop();", 1)[0]
    assert "Main_TotalElapsedFmt" not in statistics
    metrics = TASK_UI.split("void DrawScanDialogMetrics",1)[1].split("void ResetScanDialogResult",1)[0]
    assert "L(ScanUi_SpeedFmt)" in metrics and "L(Main_TotalElapsedFmt)" in metrics
    assert '"scan.metrics.speed"' in metrics and '"scan.metrics.elapsed"' in metrics
    assert "ImGui::GetContentRegionAvail().x" in metrics


def test_current_ingest_file_is_not_shown_as_waveform_completion_status():
    detail = SETUP.split("DrawScanDialogMetrics(state.scanUiMetrics.Value(), true);", 1)[1].split("const float btnW", 1)[0]
    assert "if (scanView.phase == Phase::Ingesting)" in detail
    assert "Phase::Waveforms" not in detail
    assert "state.getScanFile()" in detail
    assert "ScanDialogLeafName(file)" in detail
    assert 'ThemeInspector::RegisterLastItem("scan.dialog.file"' in detail


def test_terminal_timing_is_recorded_even_when_the_scan_popup_is_not_rendering():
    state = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
    terminal = state.split("void resolveScanWorkflowTerminalStage",1)[1].split("void clearScanWorkflowState",1)[0]
    assert "scanFinishedAtMs.compare_exchange_strong" in terminal
    timing = state.split("void beginScanTiming",1)[1].split("void markScanCompletionReadyNow",1)[0]
    assert "scanFinishedAtMs.store(0" in timing
    missing_records = (ROOT / "src/MissingRecordsCleanup.cpp").read_text(encoding="utf-8")
    cleanup = missing_records.split("bool StartGlobalMissingRecordsCleanup",1)[1].split("bool StartGlobalMissingRecordsCleanupForQa",1)[0]
    assert "state.scanFinishedAtMs.store(AppState::nowSteadyMs()" in cleanup
    assert cleanup.index("state.scanFinishedAtMs.store(") < cleanup.index("state.isScanning = false")


def test_stop_choice_preserves_original_actions_and_explicit_continue():
    assert "state.requestPauseScanTask()" in SCAN
    assert "state.requestCancelScanTask()" in SCAN
    assert "L(ScanUi_ContinueScan)" in SCAN
    assert "L(ScanUi_RevokeScan)" in SCAN
    assert "L(ScanUi_RevokeReminder)" in SCAN


def test_failure_details_have_a_separate_window():
    assert "##ScanFailureDetails" in SCAN
    assert "L(ScanUi_ViewFailures)" in SCAN
    assert "state.getScanErrorSnapshot()" in SCAN


def test_failure_details_explain_when_no_records_can_be_read():
    details = SCAN.split('BeginTransientScrollbarPopupModal("##ScanFailureDetails"', 1)[1]
    assert "scanErrorSnapshot.empty()" in details
    assert "L(ScanUi_FailureDetailsUnavailable)" in details
    assert "L(ScanUi_ReturnResult)" in details


def test_failure_details_state_the_condition_and_keep_the_path():
    details = SCAN.split('BeginTransientScrollbarPopupModal("##ScanFailureDetails"', 1)[1]
    assert "HarkenSearch::ScanFailureConditionLine(detail)" in details
    assert "Main_PathLabelSpace" in details


def test_failure_detail_copy_is_observable_for_the_isolation_qa():
    details = SCAN.split('BeginTransientScrollbarPopupModal("##ScanFailureDetails"', 1)[1]
    # The isolation run asserts the rendered text, not just a screenshot.
    assert "scan.failures.unavailable" in details
    assert 'std::string("scan.failures.") + name + ".0"' in details
    for name in ('observeRow("reason"', 'observeRow("advice"', 'observeRow("condition"', 'observeRow("path"'):
        assert name in details, name
    assert "BeginScanDialogQaTexts" in details


def test_paused_rescan_keeps_every_selected_folder():
    assert "state.lastScannedFolders = foldersToScan" in SCAN
    assert "resume ? state.lastScannedFolders" in SCAN


def test_existing_full_scan_check_can_dismiss_the_new_result_window():
    result = SCAN.split("if (BeginTransientScrollbarPopupModal(scanResultPopup", 1)[1]
    done = result.split('ThemeInspector::RegisterLastItem("scan.result.done");', 1)[1]
    assert '#if ARIS_PREVIEW_ISOLATION' in done
    assert 'ThemeInspector::RegisterLastItem("info.qaScanDone", L(Done), "src/main.cpp");' in done


def test_setup_footer_stacks_when_two_buttons_do_not_fit():
    footer = SCAN.split("if (!quickAutoStarted)", 1)[1].split("if (openScanResult)", 1)[0]
    assert "stackFooter" in footer
    assert "if (!stackFooter) ImGui::SameLine" in footer


def test_network_details_translate_identifier_with_added_context():
    details = SCAN.split('BeginTransientScrollbarPopupModal("##ScanFailureDetails"', 1)[1]
    assert 'error.find("Scan_NetworkLibraryUnreachable")' in details
    assert 'error == "Scan_NetworkLibraryUnreachable"' not in details


def test_similarity_reports_actual_saved_and_failed_results():
    # StartBatchFeatureExtraction grew a `manual` argument; anchor on the current
    # signature so the batch/publish contract keeps checking the real function.
    batch = MAIN.split("void StartBatchFeatureExtraction(AppState& state, bool recheckAll, bool manual)", 1)[1].split("\n}\n", 1)[0]
    publish = MAIN.split("static void PublishBatchSimilarityOutcome", 1)[1].split("void StartBatchFeatureExtraction", 1)[0]
    assert "BuildSimilarityIndex" in batch
    assert "SimilarityIndexScope::PendingOnly" in batch
    assert "PublishBatchSimilarityOutcome(state, progress)" in batch
    assert "PublishBatchSimilarityOutcome(state, result.progress, &result)" in batch
    assert "progress.completed - progress.failed" in publish
    assert "result->cancelled" in publish
    assert "result->issues" in publish
    assert "state.batchFeatureResults.Publish(snapshot)" in publish
    for reason in ("Silent", "SaveFailed", "AudioChanged", "ModelFailed"):
        assert "Failure::" + reason in publish
    assert "##ScanSimilarityProgress" in TASK_UI
    assert "##ScanSimilarityResult" in TASK_UI


def test_similarity_checking_progress_reaches_each_existing_surface():
    publish = MAIN.split("static void PublishBatchSimilarityOutcome", 1)[1].split("void StartBatchFeatureExtraction", 1)[0]
    panel = TASK_UI.split("void DrawSimilarityIndexProgress(AppState& state)", 1)[1].split("void DrawSimilarityIndexPanel", 1)[0]
    dialog = TASK_UI.split("void DrawScanSimilarityDialogs", 1)[1].split("std::vector<LibraryTaskRow> BuildLibraryTaskRows", 1)[0]
    background = TASK_UI.split("if (state.manualSimilarityNotice.Update", 1)[1].split("const auto pushDerivedRow", 1)[0]
    scan_footer = MAIN.rsplit("else if (state.scanSimilarityOwned)", 1)[1]
    assert "snapshot.checking = progress.checking.value_or(-1)" in publish
    for surface in (panel, dialog, background, scan_footer):
        assert ".VisibleProgress()" in surface
        assert "FormatSimilarityCheckingProgress(" in surface


def test_busy_folder_drop_keeps_current_file_and_reports_ignored_count():
    windows = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    busy = windows.split("// Process folders - add to database", 1)[1].split("// Process files", 1)[0]
    assert "setScanFile(" not in busy
    assert "scanIgnoredDropCount" in busy
    assert "showScanBusyNotice" in busy
    assert "##ScanDropBusy" in MAIN


def test_direct_file_drop_notice_counts_actual_database_writes():
    windows = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    direct = windows.split("// Process files - add individual files", 1)[1].split("return 0;", 1)[0]
    assert "if (g_appState->database.addExplicitLibraryFile(record))" in direct
    assert "scanDropImportedCount" in direct
    assert "scanDropFailedCount" in direct
    assert "##ScanDropNotice" in MAIN


def test_scan_qa_bridge_is_isolated_and_clicks_only_observed_scan_controls():
    windows = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    assert 'cmd == "scan_dialog_ui"' in windows
    bridge = windows.split('cmd == "scan_dialog_ui"', 1)[1].split('cmd == "qa_rightclick_scan"', 1)[0]
    for guard in ("#if ARIS_PREVIEW_ISOLATION", "MagicEqQaIsolationReady()",
                  "PreviewIsolationAllowsDataPathUtf8", "snapshot.frameNumber",
                  'zone.key.rfind("scan.", 0)', "s_magicEqQaPointer.pending"):
        assert guard in bridge
    assert "SendInput" not in bridge and "SetCursorPos" not in bridge


def test_reading_font_scopes_end_before_their_scan_windows():
    region = (
        TASK_UI.split("void DrawScanSimilarityDialogs", 1)[1]
        + MAIN.split("static void DrawLibrarySwitchBackground(", 1)[1].split("// New playlist dialog", 1)[0]
    )
    for match in re.finditer(r"ReadingTextScope (readingScan|readingResult|readingBusy|readingDrop|reading);", region):
        suffix = region[match.end():]
        for end in re.finditer(r"ImGui::End(?:Popup)?\(\);", suffix):
            # Skip EndPopup for nested child windows, which inherit this font.
            middle = re.sub(r'"(?:\\.|[^"\\])*"|//[^\n]*', '', suffix[:end.start()])
            depth = middle.count('{') - middle.count('}')
            if depth > 0:
                continue
            assert depth < 0, match.group(1) + " crosses EndPopup/End and leaks its font stack"
            break
        else:
            raise AssertionError("No scoped window end")
