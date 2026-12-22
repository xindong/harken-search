"""Wiring checks for the local scan failure reports.

The store itself is covered by tests/test_scan_failure_history.cpp (retention,
ordering, restart read-back). These checks keep the two ends wired: a completed
scan writes a report, and the maintenance page reads the same directory.
"""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
WINDOWS = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
CAPTURE = (ROOT / "src/ScanFailureHistoryCapture.h").read_text(encoding="utf-8")
MAINTENANCE = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
HEADER = (ROOT / "src/ScanFailureHistory.h").read_text(encoding="utf-8")
LEDGER = json.loads((ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8"))


def test_retention_window_is_thirty_days():
    assert "ScanFailureRetentionDays = 30" in HEADER


def test_both_completion_owners_record_the_same_report():
    # The UI thread and the Windows test path both commit a finished scan.
    # They must call the one shared recorder, not two drifting copies.
    assert '#include "ScanFailureHistoryCapture.h"' in MAIN
    assert '#include "ScanFailureHistoryCapture.h"' in WINDOWS
    for source, marker in ((MAIN, "state.addScanErrors(combined.errorMessages"),
                           (WINDOWS, "state.addScanErrors(combined.errorMessages")):
        after = source.split(marker, 1)[1]
        window = after[:1600]
        assert "RecordScanFailureHistory(state, combined.total" in window, marker
        # Recorded right where the failures are published, not later or twice.
        assert window.index("RecordScanFailureHistory") < 600
    assert MAIN.count("RecordScanFailureHistory(") == 1
    assert WINDOWS.count("RecordScanFailureHistory(") == 1


def test_macos_joins_current_and_retired_scans_before_destroying_state():
    host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
    shutdown = host.split("- (void)applicationWillTerminate:", 1)[1]
    before_reset = shutdown.split("_appState.reset();", 1)[0]
    assert re.search(
        r"\[self\.renderTimer invalidate\];.*"
        r"_appState->requestCancelScanTask\(\);.*"
        r"if \(_appState->scanThread\.joinable\(\)\)\s*\{\s*"
        r"_appState->scanThread\.join\(\);\s*\}.*"
        r"_appState->joinRetiredScanThreads\(\);",
        before_reset,
        re.DOTALL,
    )


def test_recorder_builds_the_report_from_the_same_rows_the_popup_shows():
    assert "input.messages = messages" in CAPTURE
    assert "input.counts = messageCounts" in CAPTURE
    assert "input.fatal = fatal" in CAPTURE
    assert "input.folders = state.lastScannedFolders" in CAPTURE
    # One task never writes two reports when both owners commit it.
    assert "recordedGeneration" in CAPTURE
    # It lives under this computer's app data, next to the other local state.
    assert "DefaultScanFailureHistoryDirectory(Platform::GetAppDataDir())" in CAPTURE
    # A scan with nothing wrong leaves no report.
    assert "if (failed <= 0 && !fatal) return {};" in CAPTURE


def test_maintenance_page_lists_and_prunes_reports():
    assert "Set_ScanFailureHistoryOpen" in MAINTENANCE
    assert "ScanFailureHistoryStore" in MAINTENANCE
    assert "PruneExpired(" in MAINTENANCE
    assert "DefaultScanFailureHistoryDirectory(Platform::GetAppDataDir())" in MAINTENANCE
    # Opening one row must read the stored document, not a remembered copy.
    assert re.search(r"scanFailureStore\.Load\(summary\.id, s_scanFailureReport\)", MAINTENANCE)
    # The stored identity is the only thing the page asks for; the path is display only.
    assert "Set_ScanFailureHistoryRetention" in MAINTENANCE


def test_history_children_end_even_when_clipped():
    for child_name in ("##ScanFailureReportList", "##ScanFailureReportDetail"):
        visibility_block = re.search(
            rf'^(?P<indent> +)if \(BeginTransientScrollbarChild\("{child_name}",[^\n]*\)\) \{{\n'
            r'.*?^(?P=indent)\}\n(?P=indent)ImGui::EndChild\(\);',
            MAINTENANCE,
            flags=re.MULTILINE | re.DOTALL,
        )
        assert visibility_block, child_name


def test_report_labels_exist_in_every_language():
    entries = {item["id"]: item for item in LEDGER["entries"]}
    for key in ("Set_ScanFailureHistory", "Set_ScanFailureHistoryRetention",
                "Set_ScanFailureHistoryOpen", "Set_ScanFailureHistoryEmpty",
                "Set_ScanFailureHistorySelect", "Set_ScanFailureHistoryOpenFailed",
                "Set_ScanFailureHistoryRefresh"):
        assert key in entries, key
        for language in ("zh", "en", "ja"):
            assert entries[key][language].strip(), (key, language)


def test_skip_message_records_the_size_and_the_threshold():
    database = (ROOT / "src/Database.cpp").read_text(encoding="utf-8")
    classification = (ROOT / "src/ScanFailureClassification.h").read_text(encoding="utf-8")
    # One threshold, stated by the scanner and by the explanation the user reads.
    assert "kScanMinimumAudioBytes = 128" in classification
    assert "kMinAudioFileSize = HarkenSearch::kScanMinimumAudioBytes" in database
    assert 'std::to_string(wi.fileSize) + " bytes, minimum "' in database
    assert '(minimum "' in database or '"): " + wi.filePath' in database


def test_no_usable_audio_explains_itself_in_one_place():
    detail_ui = (ROOT / "src/ScanFailureDetailUi.h").read_text(encoding="utf-8")
    maintenance = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    # The result popup and the maintenance page draw the same explanation.
    assert "DescribeScanFailure(" in detail_ui
    assert "DescribeScanFailure(entry.message)" in maintenance
    assert "DescribeScanFailure(error)" in main
    # Numbers come from the recorded report, never from a second hardcoded copy.
    assert "ParseScanFailureTooSmallSizes(error, bytes, minimum)" in detail_ui
    assert "128" not in detail_ui


def test_explanation_copy_exists_in_every_language():
    entries = {item["id"]: item for item in LEDGER["entries"]}
    for key in ("ScanUi_EmptyTooSmallBytesFmt", "ScanUi_EmptyTooSmallMinimumFmt",
                "ScanUi_EmptyTooSmallAdvice", "ScanUi_EmptyReason", "ScanUi_EmptyAdvice"):
        assert key in entries, key
        for language in ("zh", "en", "ja"):
            assert entries[key][language].strip(), (key, language)


def test_failure_rows_speak_plain_language_and_state_the_recorded_condition():
    entries = {item["id"]: item for item in LEDGER["entries"]}
    # Category labels are what the result summary, the detail rows and the CSV
    # export all print, so they must be readable without decoder knowledge.
    assert entries["ScanUi_FailedPath"]["zh"] == "找不到或无法访问"
    assert entries["ScanUi_FailedRead"]["zh"] == "音频损坏或格式不支持"
    assert entries["ScanUi_FailedEmpty"]["zh"] == "没有可播放的声音"
    assert entries["ScanUi_FailedSave"]["zh"] == "没能写入素材库"
    assert entries["ScanUi_FailedOther"]["zh"] == "其他问题"
    for key in ("ScanUi_SystemSaysFmt", "ScanUi_ReadFailureReason", "ScanUi_ReadFailureAdvice",
                "ScanUi_DiskReadReason", "ScanUi_DiskStalledReason", "ScanUi_DiskReadAdvice",
                "ScanUi_PathFolderReason", "ScanUi_PathMissingReason", "ScanUi_PathAdvice",
                "ScanUi_SaveFailureReason", "ScanUi_SaveCoverReason", "ScanUi_SaveRollbackReason",
                "ScanUi_SaveFailureAdvice", "ScanUi_OtherFailureReason", "ScanUi_OtherFailureAdvice"):
        assert key in entries, key
        for language in ("zh", "en", "ja"):
            assert entries[key][language].strip(), (key, language)
        assert "?" not in entries[key]["zh"], (key, "untranslated copy")
    detail_ui = (ROOT / "src/ScanFailureDetailUi.h").read_text(encoding="utf-8")
    # Every category explains itself, and the recorded system detail is kept
    # separately so the row can show the concrete condition.
    for key in ("ScanUi_ReadFailureReason", "ScanUi_DiskReadReason", "ScanUi_DiskStalledReason",
                "ScanUi_PathFolderReason", "ScanUi_PathMissingReason",
                "ScanUi_SaveFailureReason", "ScanUi_SaveCoverReason", "ScanUi_SaveRollbackReason",
                "ScanUi_OtherFailureReason"):
        assert key in detail_ui, key
    assert "ScanFailureDiagnosticText(error)" in detail_ui
    assert "ScanFailureConditionLine" in detail_ui
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    assert "ScanFailureConditionLine(detail)" in main
    maintenance = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
    assert "ScanFailureConditionLine(detail)" in maintenance


def test_expanded_row_text_is_observable_by_the_isolation_qa():
    maintenance = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
    tool = (ROOT / "tools/qa_scan_failure_history.py").read_text(encoding="utf-8")
    # The isolation run asserts the rendered text, not just a screenshot.
    for marker in ("scan-failures-detail-reason", "scan-failures-detail-advice",
                   "scan-failures-detail-path"):
        assert marker in maintenance, marker
        assert marker in tool, marker


def test_export_writes_one_csv_from_the_open_report():
    maintenance = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
    export = (ROOT / "src/ScanFailureExport.h").read_text(encoding="utf-8")
    store = (ROOT / "src/ScanFailureHistory.h").read_text(encoding="utf-8")
    dialog = (ROOT / "src/platform/scan_failure_export_dialog.h").read_text(encoding="utf-8")
    # One serializer, used by the page and by the isolation QA channel.
    assert "ExportScanFailureReportCsv(" in export
    assert "WriteScanFailureReportCsvFile(" in store
    assert "SerializeScanFailureReportCsv(" in store
    # The button exports only the report that is open, and says where it went.
    assert 'Set_ScanFailureExport' in maintenance
    assert "s_scanFailureReport, target, &error" in maintenance
    assert "Set_ScanFailureExportedFmt" in maintenance
    assert "SaveScanFailureCsvFileDialogUtf8" in dialog


def test_export_titles_exist_in_every_language():
    entries = {item["id"]: item for item in LEDGER["entries"]}
    for key in ("Set_ScanFailureExport", "Set_ScanFailureExportedFmt", "Set_ScanFailureExportFailed",
                "ScanFailureCsv_Time", "ScanFailureCsv_Folders", "ScanFailureCsv_File",
                "ScanFailureCsv_Path", "ScanFailureCsv_Category", "ScanFailureCsv_Reason",
                "ScanFailureCsv_Represented", "Dlg_FilterCsv", "Dlg_TitleExportScanFailures"):
        assert key in entries, key
        for language in ("zh", "en", "ja"):
            assert entries[key][language].strip(), (key, language)


def test_macos_export_uses_a_native_save_panel():
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    dialog = "src/platform/scan_failure_export_dialog_macos.mm"
    assert f"set(AURO_SCAN_FAILURE_EXPORT_DIALOG_SOURCE {dialog})" in cmake
    source = (ROOT / dialog).read_text(encoding="utf-8")
    assert "NSSavePanel" in source
    assert "suggestedNameUtf8" in source and "setNameFieldStringValue:" in source
    assert "[panel runModal] != NSModalResponseOK" in source


def test_macos_joins_active_and_retired_scan_threads_before_destroying_state():
    host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
    shutdown = host.split("- (void)applicationWillTerminate:", 1)[1]
    shutdown = shutdown.split("- (BOOL)applicationShouldTerminateAfterLastWindowClosed:", 1)[0]
    assert shutdown.index("_appState->requestCancelScanTask()") < shutdown.index("_appState->scanThread.join()")
    assert "if (_appState->scanThread.joinable())" in shutdown
    assert shutdown.index("_appState->scanThread.join()") < shutdown.index("_appState->joinRetiredScanThreads()")
    assert shutdown.index("_appState->joinRetiredScanThreads()") < shutdown.index("_appState.reset()")
