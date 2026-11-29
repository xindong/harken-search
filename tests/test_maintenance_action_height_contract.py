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
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.source = TOOL.read_text(encoding="utf-8")

    def test_action_height_comes_from_frame_height(self) -> None:
        self.assertIn("maintenanceActionH", self.source)
        self.assertIn("ImGui::GetFrameHeight()", self.source)

    def test_no_action_button_keeps_a_hardcoded_height(self) -> None:
        literals = re.findall(r"ImVec2\(\s*\d+\s*,\s*(\d+)\s*\)", self.source)
        heights = [int(value) for value in literals]
        self.assertEqual([height for height in heights if height != 0], [],
                         f"maintenance actions must not hardcode a pixel height: {literals}")

    def test_every_action_size_uses_the_derived_height(self) -> None:
        sizes = re.findall(
            r"(?:ActionButton|SettingsButtonRow)\(\s*L\([^)]*\),\s*(ImVec2\([^)]*\))",
            self.source)
        self.assertGreaterEqual(len(sizes), 8)
        for size in sizes:
            self.assertIn("maintenanceActionH", size, size)

    def test_source_contract_is_wired(self) -> None:
        self.assertIn("MaintenanceActionHeightContract", CMAKE)
        self.assertIn("tests/test_maintenance_action_height_contract.py", CMAKE)


if __name__ == "__main__":
    unittest.main()
