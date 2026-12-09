import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class ResultRowFilenameWrapContractTests(unittest.TestCase):
    def test_row_filename_painter_draws_bounded_complete_lines(self):
        main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("static void DrawResultRowFilename(")
        end = main.index("static const char* GetSearchMatchSourceLabel", start)
        draw = main[start:end]
        self.assertIn("ResolveWrappedFilenameLineCount", draw)
        self.assertIn("drawableHeight", draw)
        self.assertIn("ellipsis", draw)
        self.assertNotIn("displayName.c_str(), nullptr, wrapW", draw)
        self.assertNotIn("filenameLayout", draw)

        header = (ROOT / "src" / "ui" / "ResultRowFilenameLayout.h").read_text(encoding="utf-8")
        self.assertIn("ResolveWrappedFilenameLineCount", header)
        self.assertIn("std::floor", header)

    def test_name_text_uses_the_full_row_band(self):
        main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("const ImVec2 nameCellOrigin")
        block = main[start:start + 500]
        self.assertIn("wrapFileName ? nameCellOrigin.y - listCellPadY : nameCellOrigin.y", block)
        self.assertNotIn("wrappedNameRowHeightFloor", main)
        call = main[main.index("nameColAvailW,"):]
        call = call[:200]
        self.assertIn("actualRowHeight", call)

    def test_row_call_site_passes_full_row_band(self):
        main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("nameColAvailW,")
        block = main[start:start + 200]
        self.assertIn("actualRowHeight", block)

    def test_industrial_gray_changes_only_idle_played_database_filenames(self):
        main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("const bool kUseIndustrialGrayPlayedFilename")
        theme_gate = main[start:main.index("const bool kUsePreWorkspaceSemanticColors", start)]
        self.assertIn("AppTheme::Custom", theme_gate)
        self.assertIn('"HarkenSearch-industrial-gray"', theme_gate)
        self.assertIn("kThemePlayedText", theme_gate)
        self.assertIn("MakeBuiltinScheme(AppTheme::Dark).resultsPlayedText", theme_gate)

        start = main.index("const std::string activePlaybackPath")
        playback = main[start:main.index(";", start)]
        self.assertIn("state.audioEngine.isPlaying()", playback)
        self.assertNotIn("state.audioEngine.isPaused()", playback)

        start = main.index("const bool useIdlePlayedColor")
        label = main[start:main.index("if (rowSelectClicked)", start)]
        # Every guard must hold. A disjunction could color a row even while it
        # is selected or playing, with all of the expected operands still present.
        predicate = label.split("=", 1)[1].split(";", 1)[0]
        self.assertCountEqual(
            [" ".join(condition.split()) for condition in predicate.split("&&")],
            ["kUseIndustrialGrayPlayedFilename", "wasPlayed", "!isSelected",
             "!rowHovered", "!ImGui::IsItemHovered()", "activePlaybackPath != record.filePath"],
        )
        self.assertRegex(
            label,
            r"if \(useIdlePlayedColor\) \{\s*ImGui::PushStyleColor\(ImGuiCol_Text, kIdlePlayedFilenameText\);"
            r"\s*\}\s*DrawResultRowFilename\([\s\S]+?\);\s*"
            r"if \(useIdlePlayedColor\) \{\s*ImGui::PopStyleColor\(\);",
        )


if __name__ == "__main__":
    unittest.main()
