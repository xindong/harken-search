#!/usr/bin/env python3
"""HARKEN-20261125-DB-MAINTENANCE-UI: maintenance dialog grouping and progress contract.

Locks the five grouped tool blocks, the permanently reserved progress row, the
single dedicated scroll surface and the Chinese close label. Behaviour itself is
exercised on the isolated preview build; this file keeps the structure from
silently regressing.
"""
from __future__ import annotations

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
ACTIONS = (ROOT / "src/SettingsActions.inl").read_text(encoding="utf-8")
LEDGER = json.loads((ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8"))
ENTRIES = {item["id"]: item for item in LEDGER["entries"]}

GROUP_IDS = [
    "Main_HealthCenterTitle",
    "Set_SimilarAnalysisMaintenance",
    "Set_GroupInvalidRecords",
    "Set_GroupCoverIndex",
    "Set_WaveCache",
]


def _between(start: str, end: str) -> str:
    first = TOOLS.index(start)
    return TOOLS[first:TOOLS.index(end, first)]


class MaintenanceToolLayoutContract(unittest.TestCase):
    def test_groups_are_drawn_in_the_documented_order(self) -> None:
        positions = [TOOLS.index("heading(L(%s))" % key) for key in GROUP_IDS]
        self.assertEqual(positions, sorted(positions))

    def test_every_group_heading_is_observed_for_the_capture(self) -> None:
        for observed in ("maint-group-health", "maint-group-similar", "maint-group-invalid",
                         "maint-group-cover", "maint-group-wave"):
            self.assertIn('su::Observe("%s")' % observed, TOOLS)

    def test_mac_groups_explain_their_actions_without_hover(self) -> None:
        for key in ("Main_HealthExplainHint", "Set_ClearSimilarAnalysisHint",
                    "Set_CleanInvalidDescription", "Set_RebuildCoverDescription",
                    "Set_ClearDetailHint", "Set_ClearMiniHint"):
            with self.subTest(key=key):
                self.assertIn(f'ImGui::TextWrapped("%s", L({key}));', TOOLS)
                self.assertTrue(all(ENTRIES[key].get(language) for language in ("zh", "en", "ja")))

    def test_mac_keeps_follow_up_tools_after_the_five_groups(self) -> None:
        wave = TOOLS.index("heading(L(Set_WaveCache))")
        supplementary = TOOLS.index("ImGui::TextUnformatted(L(Set_ScanFailureHistory));", wave)
        relink = TOOLS.index("ActionButton(relinkLabel", supplementary)
        self.assertRegex(TOOLS[wave:supplementary], r"#ifdef __APPLE__\s+drawWaveCache\(\);")
        self.assertIn("ImGui::Separator();", TOOLS[wave:supplementary])
        self.assertIn("state.showRelinkDialog = true;", TOOLS[relink:])

    def test_progress_row_is_reserved_so_buttons_never_move(self) -> None:
        self.assertIn("drawStatusRow", TOOLS)
        body = _between("auto drawStatusRow", "heading(L(Main_HealthCenterTitle))")
        self.assertIn("ImGui::Dummy(ImVec2(availW, statusH));", body,
                      "an idle run must keep the same reserved row height")
        self.assertIn("ImGui::SameLine(0.0f, actionGap);", body,
                      "cancel stays on the same row as the progress bar")

    def test_cleanup_and_cover_rebuild_share_one_status_row(self) -> None:
        calls = re.findall(r"drawStatusRow\(", TOOLS)
        self.assertEqual(len(calls), 3, calls)  # Windows cleanup, Mac cleanup, cover rebuild
        self.assertIn("state.cleanupInvalidRecordsCancel", TOOLS)
        self.assertIn("state.requestCancelScanTask()", TOOLS)
        self.assertIn("state.coverRebuildCancel", TOOLS)

    def test_cleanup_progress_shows_percentage_and_checked_count(self) -> None:
        self.assertIn("L(Set_CleanProgressFmt)", TOOLS)
        self.assertIn('"maint-clean-cancel"', TOOLS)

    def test_cover_rebuild_progress_shows_percentage_and_scanned_count(self) -> None:
        body = _between("heading(L(Set_GroupCoverIndex))", "const auto drawWaveCache")
        self.assertIn("L(Scan_ProgressCountFmt)", body)
        self.assertRegex(body, r'snprintf\(\w+, sizeof\(\w+\), "%d%%  %s",')
        self.assertRegex(body, r'drawStatusRow\(rebuilding, progress, label,')

    def test_action_buttons_use_one_shared_width(self) -> None:
        # 行高由 #281 改成 ImGui::GetFrameHeight()，宽度仍统一取 actionW；
        # 两边都不再允许写死像素，避免同一页出现第二种按钮尺寸。
        self.assertIn("const float preferredActionW = std::min(200.0f", TOOLS)
        self.assertIn("ImGui::CalcTextSize(relinkLabel).x", TOOLS)
        self.assertIn("ImGui::GetStyle().FramePadding.x * 2.0f", TOOLS)
        self.assertIn("std::min(availW, std::max(preferredActionW, relinkLabelW))", TOOLS)
        self.assertIn("ActionButton(relinkLabel, ImVec2(actionW, actionH))", TOOLS)
        self.assertIn("const float actionH = ImGui::GetFrameHeight();", TOOLS)
        for label in ("Main_RefreshHealthBtn", "Set_ClearSimilarAnalysis", "Set_CleanInvalid2",
                      "Set_RebuildCoverIndex", "Set_ClearDetailCache", "Set_ClearMiniCache"):
            pattern = r"L\(%s\), ImVec2\(actionW, actionH\)" % label
            self.assertRegex(TOOLS, pattern)
        self.assertNotIn("ImVec2(180, 28)", TOOLS)
        self.assertNotIn("ImVec2(240, 28)", TOOLS)
        self.assertNotIn("ImVec2(actionW, 28)", TOOLS)
        self.assertNotIn("SmallActionButton(L(Set_CancelClean)", TOOLS)
        self.assertNotIn("SmallActionButton(L(Set_CancelRebuild)", TOOLS)

    def test_tool_dialog_has_exactly_one_scroll_surface(self) -> None:
        self.assertIn('ImGui::BeginPopupModal("###SettingsTool",nullptr,ImGuiWindowFlags_NoTitleBar'
                      '|ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse)', ACTIONS)
        self.assertIn('ImGui::BeginChild("SettingsToolBody"', ACTIONS)

    def test_mac_maintenance_modal_tracks_the_current_viewport(self) -> None:
        placement = ACTIONS[:ACTIONS.index('ImGui::BeginPopupModal("###SettingsTool"')]
        self.assertRegex(placement, r'#ifdef __APPLE__\s+if \(editor\.action == "maintenance"\)')
        self.assertIn("viewport->WorkSize.x - 40.f", placement)
        self.assertIn("viewport->WorkSize.y - 40.f", placement)
        self.assertIn("ImGui::SetNextWindowPos(maintenanceCenter, ImGuiCond_Always", placement)
        self.assertRegex(placement, r"ImGui::SetNextWindowSize\(ImVec2\(maintenanceWidth, maintenanceHeight\),\s*ImGuiCond_Always\)")

    def test_close_label_is_chinese(self) -> None:
        self.assertEqual(ENTRIES["Main_CloseBtn"]["zh"], "关闭")

    def test_new_copy_exists_in_every_language(self) -> None:
        for key in ("Set_GroupInvalidRecords", "Set_GroupCoverIndex", "Set_CleanProgressFmt"):
            entry = ENTRIES[key]
            for language in ("zh", "en", "ja"):
                self.assertTrue(entry.get(language), "%s is missing %s" % (key, language))
        self.assertEqual(ENTRIES["Set_GroupInvalidRecords"]["zh"], "无效记录清理")
        self.assertEqual(ENTRIES["Set_GroupCoverIndex"]["zh"], "封面索引")
        self.assertEqual(ENTRIES["Set_CleanProgressFmt"]["zh"].count("%d"), 3)

    def test_disabled_scopes_are_paired(self) -> None:
        begins = len(re.findall(r"ImGui::BeginDisabled\(", TOOLS))
        ends = len(re.findall(r"ImGui::EndDisabled\(\);", TOOLS))
        self.assertEqual(begins, ends,
                         "every BeginDisabled in the maintenance tools needs its EndDisabled "
                         "(4 open / 3 close leaked a disabled scope over the rest of the frame)")
        self.assertGreater(begins, 0)
        # SettingsActions.inl draws no disabled scope of its own; keep the balance local.
        self.assertEqual(len(re.findall(r"ImGui::BeginDisabled\(", ACTIONS)),
                         len(re.findall(r"ImGui::EndDisabled\(\);", ACTIONS)))

    def test_similar_clear_cancel_sits_outside_the_disabled_scope(self) -> None:
        body = _between("L(Set_ClearSimilarConfirmFmt)",
                        "#ifdef _WIN32")
        self.assertEqual(len(re.findall(r"ImGui::BeginDisabled\(", body)), 1, body)
        self.assertEqual(len(re.findall(r"ImGui::EndDisabled\(\);", body)), 1, body)
        close = body.index("ImGui::EndDisabled();")
        confirm_observe = body.index('su::Observe("similar-clear-confirm");')
        cancel = body.index("L(Set_CancelClearSimilar)")
        self.assertGreater(close, confirm_observe,
                           "close the confirm scope once the confirm button is submitted")
        self.assertLess(close, cancel,
                        "'取消' must stay clickable: close the scope before drawing it")


if __name__ == "__main__":
    unittest.main()
