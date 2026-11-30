import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "src" / "SettingsMaintenanceTools.inl"
CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")


class MaintenanceActionHeightContractTests(unittest.TestCase):
    """数据库维护页的动作按钮高度必须跟随当前界面行高。

    固定 28 px 只在字体 14 / 内边距 5 的缩放下刚好够；字体 18 + 内边距 8 时行高是 34 px，
    少掉的高度会被上内边距吃掉，文字落到按钮底部（用户 2026-11-26 反馈的「有点偏下」）。

    唯一的例外是清理进度行里的「取消清理」：它嵌在固定 22 px 的进度条行里，
    由分组卡单独设计为 statusH，不跟随动作按钮行高。
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.source = TOOL.read_text(encoding="utf-8")

    def test_action_height_comes_from_frame_height(self) -> None:
        self.assertIn("actionH", self.source)
        self.assertIn("ImGui::GetFrameHeight()", self.source)

    def test_no_action_button_keeps_a_hardcoded_height(self) -> None:
        self.assertNotRegex(
            self.source,
            r"(?:ActionButton|SettingsButtonRow)\(\s*L\([^)]*\),\s*ImVec2\([^)]*,\s*\d+\s*\)",
            "maintenance actions must not hardcode a pixel height")

    def test_every_action_size_uses_the_derived_height(self) -> None:
        sizes = re.findall(
            r"(?:ActionButton|SettingsButtonRow)\(\s*L\([^)]*\),\s*(ImVec2\([^)]*\))",
            self.source)
        self.assertGreaterEqual(len(sizes), 8)
        for size in sizes:
            self.assertIn("actionH", size, size)

    def test_progress_row_cancel_keeps_the_reserved_row_height(self) -> None:
        # 进度行的「取消清理」跟随预留状态行高度，不能改成动作行高，否则进度行会被撑开。
        self.assertRegex(
            self.source,
            r"ActionButton\(cancelLabel,\s*ImVec2\(cancelW,\s*statusH\)")

    def test_source_contract_is_wired(self) -> None:
        self.assertIn("MaintenanceActionHeightContract", CMAKE)
        self.assertIn("tests/test_maintenance_action_height_contract.py", CMAKE)


if __name__ == "__main__":
    unittest.main()
