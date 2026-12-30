import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class ResultRowFilenameWrapContractTests(unittest.TestCase):
    def test_row_filename_painter_draws_bounded_complete_lines(self):
        painter = (ROOT / "src" / "SearchResultText.cpp").read_text(encoding="utf-8")
        start = painter.index("void DrawResultRowFilename(")
        end = painter.index("static const char* GetSearchMatchSourceLabel", start)
        draw = painter[start:end]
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

    def test_other_themes_keep_their_played_filename_color(self):
        main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("const bool kUseIndustrialGrayPlayedFilename")
        theme_gate = main[start:main.index(";", start)].split("=", 1)[1]
        self.assertCountEqual(
            [" ".join(condition.split()) for condition in theme_gate.split("&&")],
            [
                "state.settings.theme == AppTheme::Custom",
                "ThemeColors::customized()",
                'state.settings.customThemeName == "HarkenSearch-industrial-gray"',
                "ImGui::ColorConvertFloat4ToU32(kThemePlayedText) == IM_COL32(212, 212, 212, 255)",
                "ImGui::ColorConvertFloat4ToU32(kCurrentModules.results.background) == IM_COL32(37, 40, 43, 255)",
            ],
        )
        self.assertIn("kThemePlayedText = kCurrentModules.results.playedText;", main)
        self.assertIn("MakeBuiltinScheme(AppTheme::Dark).resultsPlayedText", main)

        label = main.index("const bool useIdlePlayedColor")
        played_color = main.rindex("if (wasPlayed)", 0, label)
        self.assertRegex(
            main[played_color:label],
            r"if \(wasPlayed\) \{\s*ImGui::PushStyleColor\(ImGuiCol_Text, kThemePlayedText\);\s*\}",
        )

    def test_playing_filename_exclusion_tracks_the_loaded_file(self):
        main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("const std::string activePlaybackPath")
        playback = main[start:main.index(";", start)]
        self.assertRegex(
            playback,
            r"=\s*kUseIndustrialGrayPlayedFilename && state\.audioEngine\.isPlaying\(\)"
            r"\s*\?\s*state\.audioEngine\.getLoadedFilePath\(\)\s*:\s*std::string\{\}$",
        )


if __name__ == "__main__":
    unittest.main()
