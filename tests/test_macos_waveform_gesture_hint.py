import json
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]


class MacWaveformGestureHintTest(unittest.TestCase):
    def test_mac_hint_keeps_middle_click_optional(self):
        source = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        start = source.index("s_mainWaveformHelpRegionKey")
        hint = source[start:source.index("L(Main_FadeHandlesHint)", start)]
        self.assertRegex(
            hint,
            r"#if defined\(__APPLE__\)\s+ImGui::TextUnformatted\(L\(Main_MainAreaSelectHintMac\)\);"
            r"\s+#else\s+ImGui::TextUnformatted\(L\(Main_MainAreaSelectHint\)\);",
        )
        ledger = json.loads((ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8"))
        entries = {entry["id"]: entry for entry in ledger["entries"]}
        mac_hint = entries["Main_MainAreaSelectHintMac"]
        self.assertIn("右键: 设出点", mac_hint["zh"])
        self.assertIn("有中键的鼠标", mac_hint["zh"])
        self.assertIn("if your mouse has one", mac_hint["en"])
        self.assertIn("中ボタンがある場合", mac_hint["ja"])


if __name__ == "__main__":
    unittest.main()
