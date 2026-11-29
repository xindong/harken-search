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
    # The UI thread and the Windows harness path both commit a finished scan.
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


def test_report_labels_exist_in_every_language():
    entries = {item["id"]: item for item in LEDGER["entries"]}
    for key in ("Set_ScanFailureHistory", "Set_ScanFailureHistoryRetention",
                "Set_ScanFailureHistoryOpen", "Set_ScanFailureHistoryEmpty",
                "Set_ScanFailureHistorySelect", "Set_ScanFailureHistoryOpenFailed",
                "Set_ScanFailureHistoryRefresh"):
        assert key in entries, key
        for language in ("zh", "en", "ja"):
            assert entries[key][language].strip(), (key, language)
