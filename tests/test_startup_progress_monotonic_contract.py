"""Contract: the startup loading page reports one monotonic 0/7..7/7 sequence.

Guards the card TASK-20261127-432EA4 fix:
- cover preheat stays on the final stage instead of opening a second 0/1 scale,
- 0/7 is reported right next to database.open,
- 7/7 appears only in the final completion report,
- the loading page itself never lets the bar move backwards and adds a
  "still working" note when one stage is stuck for five seconds,
- the mount copy no longer claims an integrity check the app does not run.
"""
from __future__ import annotations

import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src" / "WindowsMain.cpp").read_text(encoding="utf-8")
MAC_SOURCE = (ROOT / "src" / "platform" / "macos_app_host.mm").read_text(encoding="utf-8")
WEB_UI = (ROOT / "src" / "StartupWebUi.cpp").read_text(encoding="utf-8")
LOADING_HTML = WEB_UI.split("std::wstring BuildFlashUiLoadingHtml(", 1)[1].split("\n}\n", 1)[0]
LOADING_SCREEN = SOURCE.split("static void RunWebView2LoadingScreen(", 1)[1].split("\n}\n", 1)[0]
JS_HARNESS = Path(__file__).with_name("startup_progress_behavior.js")
LEDGER = json.loads((ROOT / "locale" / "harken.ui.strings.json").read_text(encoding="utf-8"))
ENTRIES = {entry["id"]: entry for entry in LEDGER["entries"]}


class StartupProgressSequenceContract(unittest.TestCase):
    def test_loading_screen_has_no_second_denominator(self) -> None:
        self.assertNotIn("presentProgress(0, 1", LOADING_SCREEN)
        self.assertNotIn("presentProgress(1, 1", LOADING_SCREEN)
        self.assertEqual(LOADING_SCREEN.count("presentProgress(6, kStartupPhaseTotal"), 2)

    def test_cover_preheat_labels_stay_on_final_stage(self) -> None:
        self.assertIn("presentProgress(6, kStartupPhaseTotal, L(Splash_PrepareCoverList))", LOADING_SCREEN)
        self.assertIn("presentProgress(6, kStartupPhaseTotal, L(Splash_WarmFirstCover))", LOADING_SCREEN)

    def test_seven_of_seven_is_reported_once_at_completion(self) -> None:
        self.assertNotIn("progressCb(7, 7", SOURCE)
        self.assertNotIn("report(7, kStartupPhaseTotal", SOURCE)
        self.assertIn("const int finalLoaded = finalTotal;", LOADING_SCREEN)

    def test_zero_phase_is_reported_next_to_database_open(self) -> None:
        phase0 = SOURCE.index("// Phase 0: 打开数据库")
        layout = SOURCE.index(
            "const auto dataLayout = Platform::HarkenUserData::EnsureLayout();", phase0)
        zero = SOURCE.index(
            "report(0, kStartupPhaseTotal, L(Splash_StageMountIntegrity));", phase0)
        opened = SOURCE.index("bool opened = dataLayout.readOnly", phase0)
        self.assertLess(layout, zero)
        self.assertLess(zero, opened)

    def test_final_frame_is_painted_before_the_loading_page_closes(self) -> None:
        # ExecuteScript is async: closing immediately leaves the bar at 86%.
        tail = LOADING_SCREEN.rsplit(
            'webview->ExecuteScript(BuildProgressScript(finalLoaded, finalTotal, L(Done)).c_str(), nullptr);', 1)[-1]
        match = re.search(r"for \(int i = 0; i < (\d+); \+\+i\) \{", tail)
        self.assertIsNotNone(match, "final paint pump missing")
        self.assertGreaterEqual(int(match.group(1)), 10)
        self.assertIn("pumpUi();", tail)

    def test_loading_page_clamps_progress_and_hints_after_five_seconds(self) -> None:
        self.assertIn("shownPct = Math.max(shownPct, pct);", LOADING_HTML)
        self.assertIn("const SLOW_HINT_MS = 5000;", LOADING_HTML)
        self.assertIn('detail.textContent = stageDetail + " · " + slowHint;', LOADING_HTML)
        self.assertIn("const slowHint = ", LOADING_HTML)
        self.assertIn("Splash_StageSlowHint", ENTRIES)

    @unittest.skipUnless(shutil.which("node"), "node is required for the page behavior test")
    def test_loading_page_behavior_matches_the_contract(self) -> None:
        # Run the real updateProgress() with fake DOM elements and a fake clock:
        # five-second hint, repeated reports and stage switches must all hold.
        start = LOADING_HTML.index("    let exitStarted = false;")
        end = LOADING_HTML.index("    window.startExitTransition = function", start)
        snippet = LOADING_HTML[start:end]
        self.assertIn("window.updateProgress", snippet)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "snippet.js"
            path.write_text(snippet, encoding="utf-8")
            result = subprocess.run(
                [shutil.which("node"), str(JS_HARNESS), str(path)],
                capture_output=True, text=True, encoding="utf-8", errors="replace")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("ok", result.stdout)

    def test_mount_copy_does_not_claim_an_integrity_check(self) -> None:
        mount = ENTRIES["Splash_StageMountIntegrity"]
        self.assertEqual(mount["zh"], "正在打开数据库…")
        for language in ("zh", "en", "ja"):
            self.assertNotIn("校验", mount[language])
            self.assertNotIn("ntegrity", mount[language].lower())
            self.assertNotIn("整合性", mount[language])
        slow = ENTRIES["Splash_StageSlowHint"]
        self.assertIn("仍在进行", slow["zh"])

    def test_macos_open_phase_renders_the_shared_mount_copy(self) -> None:
        phase_text = MAC_SOURCE.split("static LStr StartupPhaseText(", 1)[1].split("\n}\n", 1)[0]
        self.assertRegex(
            phase_text, r"case StartupPhase::OpenDatabase:\s*return LStr::Splash_StageMountIntegrity;")
        self.assertIn("GetLocalizedString(StartupPhaseText(phase, !_startupCovers.empty()))", MAC_SOURCE)

    def test_every_stage_message_comes_from_the_ledger(self) -> None:
        # No literal UI copy on the startup progress call sites.
        for marker in ("presentProgress(", "report(", "progressCb("):
            for line in SOURCE.splitlines():
                stripped = line.strip()
                if not stripped.startswith(marker) or "L(Splash_" not in stripped:
                    continue
                self.assertNotRegex(stripped, r'u8"|"[^"]*[\u4e00-\u9fff]')


if __name__ == "__main__":
    unittest.main()
