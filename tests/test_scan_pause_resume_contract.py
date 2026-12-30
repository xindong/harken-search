import unittest
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
QUICK_SCAN_MENUS = "\n".join(
    (ROOT / "src" / name).read_text(encoding="utf-8")
    for name in ("main.cpp", "BrowserFolderTree.cpp", "FolderTreeNode.cpp")
)
WINDOWS_MAIN = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
HELPER = (ROOT / "src/FolderTreeContextActions.h").read_text(encoding="utf-8")
APP = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
CMAKE = (ROOT / "cmake/harken_search_behavior_tests.cmake").read_text(encoding="utf-8")
LOCALIZED = {
    entry["id"]: entry
    for entry in json.loads(
        (ROOT / "locale" / "harken.ui.strings.json").read_text(encoding="utf-8")
    )["entries"]
}


class ScanPauseResumeContract(unittest.TestCase):
    def test_four_quick_menu_sites_converge_on_quick_intent(self):
        self.assertEqual(QUICK_SCAN_MENUS.count("MenuItem(L(Scan_QuickScan))"), 4)
        self.assertIn("bool autoStart = false", HELPER)
        self.assertIn("state.scanDialogAutoStart = autoStart", HELPER)
        self.assertNotIn("PrepareQuickScanDialogForPath(state, folder.path, true)", MAIN)
        self.assertNotIn("PrepareQuickScanDialogForPath(state, folderPath, true)", MAIN)

    def test_manual_and_internal_paths_do_not_inherit_quick_intent(self):
        self.assertIn("bool scanDialogAutoStart = false", APP)
        self.assertIn("state.scanDialogAutoStart = false", MAIN)
        self.assertIn("state.scanDialogAutoStart = false", WINDOWS_MAIN)

    def test_quick_start_uses_shared_update_worker(self):
        marker = "if (state.scanDialogAutoStart && !state.pendingScanFolders.empty())"
        self.assertIn(marker, MAIN)
        start = MAIN.index(marker)
        end = MAIN.index("if (!quickAutoStarted", start)
        block = MAIN[start:end]
        self.assertIn("startScanForFolders(state.pendingScanFolders, false)", block)
        self.assertIn("ImGui::CloseCurrentPopup()", block)

    def test_contract_is_registered_as_source_only_ctest(self):
        self.assertIn("TestScanPauseResumeContract", CMAKE)
        self.assertIn("tests/test_scan_pause_resume_contract.py", CMAKE)

    def test_shared_worker_passes_one_stop_policy_to_database(self):
        self.assertIn("&state.scanStopDisposition", MAIN)
        self.assertIn("state.requestPauseScanTask()", MAIN)
        self.assertIn("state.requestCancelScanTask()", MAIN)
        self.assertNotIn("&state.scanStopDisposition", WINDOWS_MAIN)

    def test_keep_committed_cancel_is_limited_to_direct_drive_root_drops(self):
        self.assertIn("const bool directDriveRootDrop = !dropTruncated && files.empty()", WINDOWS_MAIN)
        self.assertIn("std::all_of(folders.begin(), folders.end()", WINDOWS_MAIN)
        self.assertIn("pendingScanIsDirectDriveRootDrop = directDriveRootDrop", WINDOWS_MAIN)
        self.assertIn("pendingScanIsDirectDriveRootDrop = false", HELPER)
        self.assertIn("!lightweightInsert && state.pendingScanIsDirectDriveRootDrop", MAIN)
        self.assertIn("beginNewScanTask(keepCommittedOnCancel)", MAIN)
        self.assertIn("scanKeepCommittedOnCancel.load", APP)
        self.assertIn("ScanStopDisposition::CancelKeepCommitted", APP)

    def test_pause_and_cancel_are_distinct_summaries(self):
        self.assertIn("scanWasPaused", MAIN)
        self.assertIn("scanView.phase == Phase::Paused", MAIN)
        self.assertIn("L(Main_PauseKeepBtn)", MAIN)
        self.assertIn("L(ScanUi_RevokeScan)", MAIN)
        self.assertIn("L(ScanUi_Rescan)", MAIN)
        self.assertEqual(LOCALIZED["Main_PauseKeepBtn"]["zh"], "暂停并保留")
        self.assertEqual(LOCALIZED["ScanUi_RevokeScan"]["zh"], "撤销本次入库")
        self.assertEqual(LOCALIZED["ScanUi_CancelKeepCommittedAction"]["zh"], "取消扫描，保留已入库内容")
        self.assertIn("已经入库的数据会保留", LOCALIZED["ScanUi_CancelKeepCommittedReminder"]["zh"])
        self.assertIn("原文件不动", LOCALIZED["ScanUi_RevokeReminder"]["zh"])
        self.assertIn("state.lastScannedPath", MAIN)

    def test_only_paused_rescan_action_has_skip_imported_tooltip(self):
        actions = MAIN.split("const bool showRescan =", 1)[1].split(
            'ThemeInspector::RegisterLastItem("scan.result.rescan")', 1
        )[0]
        self.assertIn("const bool resume = scanView.phase == Phase::Paused;", actions)
        self.assertIn("resume ? L(ScanUi_Rescan) : L(ScanUi_ChooseAgain)", actions)
        self.assertRegex(
            actions,
            r'\}\s*if \(resume\) HarkenSearch::SetTooltip\("%s", L\(ScanUi_RescanSkipImportedHint\)\);\s*$',
        )

    def test_rescan_skip_imported_tooltip_matches_all_three_locales(self):
        expected = {
            "zh": "重跑上次扫描的文件夹；已在库中的会自动跳过。",
            "en": "Re-scan the folders from last time; items already in the library are skipped automatically.",
            "ja": "前回スキャンしたフォルダーを再実行します。ライブラリにある項目は自動でスキップされます。",
        }
        entry = LOCALIZED["ScanUi_RescanSkipImportedHint"]
        for language, text in expected.items():
            with self.subTest(language=language):
                self.assertEqual(entry[language], text)

    def test_stop_choice_does_not_add_a_third_primary_scan_button(self):
        active_start = MAIN.index("const bool showBackgroundContinueButton")
        active_end = MAIN.index("if (BeginTransientScrollbarPopupModal(", active_start)
        active_block = MAIN[active_start:active_end]
        self.assertIn('aura::ui::ActionButton(L(Main_StopBtn)', active_block)
        self.assertNotIn('aura::ui::ActionButton(L(Main_PauseKeepBtn)', active_block)
        self.assertIn('ImGui::OpenPopup((std::string(L(Scan_StopScan)) + "##ScanStopChoice").c_str())', active_block)
        self.assertIn('aura::ui::ActionButton(L(Main_PauseKeepBtn), ImVec2(0, 32.f)', MAIN)
        self.assertIn('aura::ui::FittedActionButtonSize(cancelActionLabel, ImVec2(0.0f, 32.0f))', MAIN)
        self.assertIn('ScanDialogNextAction(cancelActionSize.x);', MAIN)
        self.assertIn('aura::ui::ActionButton(cancelActionLabel, cancelActionSize', MAIN)
        self.assertIn('L(ScanUi_RevokeScan)', MAIN)
        self.assertIn('L(ScanUi_CancelKeepCommittedAction)', MAIN)
        self.assertIn("L(ScanUi_ContinueScan)", MAIN)
        self.assertEqual(LOCALIZED["Main_StopBtn"]["zh"], "停止…")
        self.assertEqual(LOCALIZED["Scan_StopScan"]["zh"], "停止扫描")

    def test_keep_committed_stop_preserves_counts_but_rollback_zeroes_them(self):
        initial_start = MAIN.index("bool cancelled = isCancelled();")
        finish_start = MAIN.index("auto finishInterruptedScanSession", initial_start)
        initial = MAIN[initial_start:finish_start]
        self.assertIn("HarkenSearch::PlanScanStop(stopDisposition);", initial)
        self.assertRegex(
            initial,
            r"const bool keepCommittedInterrupted =\s*paused \|\| \(cancelled && stopPlan\.keepCommitted\);",
        )
        zero = initial.split("auto zeroCancelledSummary = [&]() {", 1)[1].split("};", 1)[0]
        for count in ("added", "updated", "removed", "ingested"):
            self.assertIn(f"combined.{count} = 0;", zero)
        rollback_start = MAIN.index("const bool rollbackOk =", finish_start)
        finish_end = MAIN.index("};", rollback_start)
        keep = MAIN[finish_start:rollback_start]
        rollback = MAIN[rollback_start:finish_end]
        self.assertIn("if (keepCommitted)", keep)
        self.assertIn("scanDb.discardScanRollbackSession();", keep)
        self.assertNotIn("zeroCancelledSummary();", keep)
        self.assertIn("scanDb.rollbackActiveScanSession(&state.backfillQueue);", rollback)
        self.assertIn("zeroCancelledSummary();", rollback)
        resume_start = MAIN.index("const bool resumeBackground =", finish_end)
        resume_end = MAIN.index("if (!cancelled && !resumeBackground) {", resume_start)
        before_resume = MAIN[finish_end:resume_start]
        self.assertEqual(before_resume.count("finishInterruptedScanSession("), 2)
        self.assertRegex(
            before_resume,
            r"if \(keepCommittedInterrupted \|\| rollbackCancelled\) \{\s*"
            r"finishInterruptedScanSession\(keepCommittedInterrupted\);\s*\}",
        )
        self.assertIn("finishInterruptedScanSession(completionPlan.keepCommitted);", before_resume)
        resume = MAIN[resume_start:resume_end]
        before_queue, after_queue = resume.split("const auto queueSnapshot =", 1)
        finish = "finishInterruptedScanSession(stopPlan.keepCommitted);"
        self.assertEqual(before_queue.count(finish), 1)
        self.assertEqual(after_queue.count(finish), 1)
        self.assertLess(after_queue.index(finish),
                        after_queue.index("scanDb.discardScanRollbackSession();"))

    def test_full_scan_timeout_cannot_publish_false_completion(self):
        wait_start = MAIN.index("constexpr int64_t kCompletionWaitTimeoutMs")
        wait_end = MAIN.index("if (state.isScanTaskCancelled", wait_start)
        wait_block = MAIN[wait_start:wait_end]
        self.assertIn(
            "if (!precomputeWaveforms &&\n"
            "                                elapsedMs >= kCompletionWaitTimeoutMs)",
            wait_block,
        )
        self.assertIn(
            "if (waitTimedOut && !precomputeWaveforms &&",
            wait_block,
        )


if __name__ == "__main__":
    unittest.main()
