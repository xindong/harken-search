import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class ImGuiWideCodepointContract(unittest.TestCase):
    """ImGui must address codepoints above U+FFFF on every platform.

    Windows used to build with ImGui's 16-bit ImWchar default while only macOS
    defined IMGUI_USE_WCHAR32, so a font range written as 0x1F300 was stored as
    0xF300 and emoji never reached the atlas - names containing them drew as
    fallback boxes even though the glyphs existed in the system font.
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        cls.main = (ROOT / "src" / "WindowsMain.cpp").read_text(encoding="utf-8")

    def test_compile_definition_is_global(self) -> None:
        self.assertIn("add_compile_definitions(IMGUI_USE_WCHAR32)", self.cmake)
        # A per-target definition is what kept Windows on 16-bit codepoints.
        self.assertNotIn(
            "target_compile_definitions(HarkenSearch PRIVATE IMGUI_USE_WCHAR32)", self.cmake
        )
        self.assertNotIn(
            "target_compile_definitions(TestPlatformMacUiFonts PRIVATE IMGUI_USE_WCHAR32)", self.cmake
        )

    def test_font_config_does_not_re_enable_the_16_bit_default(self) -> None:
        imconfig = (ROOT / "thirdparty" / "imgui" / "imconfig.h").read_text(encoding="utf-8")
        for line in imconfig.splitlines():
            stripped = line.strip()
            if stripped.startswith("//"):
                continue
            self.assertNotIn("IMGUI_USE_WCHAR32", stripped, "imconfig must not override the build setting")

    def test_symbol_ranges_stay_above_the_bmp(self) -> None:
        # The merge only makes sense if the ranges are supplementary-plane codepoints;
        # a 16-bit ImWchar would silently truncate them.
        body = self.main.split("static const ImWchar kSymbolRanges[]", 1)[1].split("};", 1)[0]
        self.assertIn("0x1F300", body)
        self.assertIn("0x1FAFF", body)

    def test_symbol_merge_does_not_take_lucide_private_use(self) -> None:
        # Segoe UI Symbol has real glyphs at Lucide's refresh (U+E145) and
        # folder-open (U+E247). The first merged source wins, so the symbol
        # face must exclude the same span LucideFont.cpp merges afterwards.
        exclude = self.main.split("kLucidePrivateUse[]", 1)[1].split("};", 1)[0]
        self.assertIn("0xE042", exclude)
        self.assertIn("0xE55E", exclude)
        self.assertIn("symbols.GlyphExcludeRanges = kLucidePrivateUse", self.main)
        lucide = (ROOT / "src" / "LucideFont.cpp").read_text(encoding="utf-8")
        span = lucide.split("kGlyphRange[]", 1)[1].split("};", 1)[0]
        self.assertIn("0xE042", span)
        self.assertIn("0xE55E", span)


if __name__ == "__main__":
    unittest.main()
