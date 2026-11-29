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

    def test_progress_row_is_reserved_so_buttons_never_move(self) -> None:
        self.assertIn("drawStatusRow", TOOLS)
        body = _between("auto drawStatusRow", "heading(L(Main_HealthCenterTitle))")
        self.assertIn("ImGui::Dummy(ImVec2(availW, statusH));", body,
                      "an idle run must keep the same reserved row height")
        self.assertIn("ImGui::SameLine(0.0f, actionGap);", body,
                      "cancel stays on the same row as the progress bar")

    def test_cleanup_and_cover_rebuild_share_one_status_row(self) -> None:
        calls = re.findall(r"drawStatusRow\(", TOOLS)
        self.assertEqual(len(calls), 2, calls)  # cleanup + cover rebuild
        self.assertIn("state.cleanupInvalidRecordsCancel", TOOLS)
        self.assertIn("state.coverRebuildCancel", TOOLS)

    def test_cleanup_progress_shows_percentage_and_checked_count(self) -> None:
        self.assertIn("L(Set_CleanProgressFmt)", TOOLS)
        self.assertIn('"maint-clean-cancel"', TOOLS)

    def test_action_buttons_use_one_shared_width(self) -> None:
        self.assertIn("const float actionW = std::min(200.0f", TOOLS)
        for label in ("Main_RefreshHealthBtn", "Set_ClearSimilarAnalysis", "Set_CleanInvalid2",
                      "Set_RebuildCoverIndex", "Set_ClearDetailCache", "Set_ClearMiniCache"):
            pattern = r"L\(%s\), ImVec2\(actionW, 28\)" % label
            self.assertRegex(TOOLS, pattern)
        self.assertNotIn("ImVec2(180, 28)", TOOLS)
        self.assertNotIn("ImVec2(240, 28)", TOOLS)
        self.assertNotIn("SmallActionButton(L(Set_CancelClean)", TOOLS)
        self.assertNotIn("SmallActionButton(L(Set_CancelRebuild)", TOOLS)

    def test_tool_dialog_has_exactly_one_scroll_surface(self) -> None:
        self.assertIn('ImGui::BeginPopupModal("###SettingsTool",nullptr,ImGuiWindowFlags_NoTitleBar'
                      '|ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse)', ACTIONS)
        self.assertIn('ImGui::BeginChild("SettingsToolBody"', ACTIONS)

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


if __name__ == "__main__":
    unittest.main()
