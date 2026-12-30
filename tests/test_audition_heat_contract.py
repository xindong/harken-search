import json
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


class AuditionHeatContract(unittest.TestCase):
    def test_legacy_transfers_do_not_record_counts(self):
        for path in ("src/main.cpp", "src/WindowsMain.cpp", "src/AppState.h",
                     "src/WwiseTransferPanel.cpp", "src/Database.h", "src/Database.cpp"):
            with self.subTest(path=path):
                self.assertIsNone(re.search(
                    r"\b(?:queueUseCount|incrementUseCount|CountDragOutUse|CountWwiseTransferUseOnce)\b",
                    read(path)))
        self.assertIsNone(re.search(r"\buse_count\b", read("src/Database.cpp")))
        for path in ("src/main.cpp", "src/WwiseTransferPanel.cpp"):
            with self.subTest(path=path):
                self.assertIsNone(re.search(r"\b(?:incrementPlayCount|RecordSuccessfulPlayStats)\(", read(path)))
        windows = read("src/WindowsMain.cpp")
        self.assertNotIn("incrementPlayCount(", windows)
        # One recording site for both hosts: the shared audio-load pump.
        self.assertEqual(windows.count("RecordSuccessfulPlayStats("), 0)
        self.assertEqual(read("src/platform/macos_app_host.mm").count("RecordSuccessfulPlayStats("), 0)
        self.assertEqual(read("src/AppFrameLoop.cpp").count("RecordSuccessfulPlayStats("), 1)

    def test_new_label_is_in_the_standard_dictionary(self):
        entries = json.loads(read("locale/harken.ui.strings.json"))["entries"]
        labels = {entry["id"]: entry for entry in entries}
        self.assertFalse("Col_UseCount" in labels, "old usage-count label is still present")
        label = labels["Col_AuditionHeat"]
        self.assertEqual((label["zh"], label["en"], label["ja"]),
                         ("试听热度", "Audition Heat", "試聴頻度"))

    def test_scrollable_table_keeps_its_existing_columns_and_order(self):
        main = read("src/main.cpp")
        setup = main.split("// File table with sortable columns", 1)[1]
        setup = setup.split("ImGui::TableSetupScrollFreeze(", 1)[0]
        columns = re.findall(r'ImGui::TableSetupColumn\(\s*(?:L\((Col_\w+)\)|u8"([^"]+)"),', setup)
        self.assertEqual(setup.count("ImGui::TableSetupColumn("), len(columns))
        self.assertEqual([localized or literal for localized, literal in columns], [
            "Col_FileName", "Col_Waveform", "Col_Duration", "Col_Format", "Col_Size", "Col_SampleRate",
            "Col_Description", "Col_Keywords", "Col_Channels", "Col_Category", "Col_Artist",
            "Col_Album", "Col_BPM", "Col_MusicalKey", "Col_Mood", "Col_DateAdded",
            "Col_FilePath", "Col_Cover", "LUFS", "RMS", "TruePeak", "Col_Rating", "Col_Composer", "Col_Year",
            "Col_AuditionHeat",
        ])
        columns_header = read("src/ResultsTableColumns.h")
        self.assertIn("kResultsCoverColumnIndex = 17;", columns_header)
        self.assertIn("kResultsLegacyColumnCount = kResultsCoverColumnIndex + 4;", columns_header)
        self.assertIn("kResultsNewMetadataColumnCount = 2;", columns_header)
        self.assertIn("kResultsHeatColumnCount = 1;", columns_header)
        self.assertIn("const int coverColumnCount = state.settings.showCoverColumn ? 1 : 0;", setup)
        self.assertIn("const int legacyColumnCount = kResultsLegacyColumnCount + coverColumnCount;", setup)
        self.assertEqual(re.findall(r"const int totalColumns = ([^;]+);", setup), [
            "legacyColumnCount + (browserFileTable ? 0 : kResultsTailColumnCount)",
        ])
        self.assertRegex(
            setup,
            r"if \(state\.settings\.showCoverColumn\) \{\s+ImGui::TableSetupColumn\(L\(Col_Cover\),",
        )
        self.assertRegex(
            setup,
            r"if \(!browserFileTable\) \{\s+const auto metadataColumnFlags = "
            r"ImGuiTableColumnFlags_WidthFixed \|\s+"
            r"ImGuiTableColumnFlags_DefaultHide \| ImGuiTableColumnFlags_NoSort;\s+"
            r"ImGui::TableSetupColumn\(L\(Col_Composer\), metadataColumnFlags,[^\n]+\n\s+"
            r"ImGui::TableSetupColumn\(L\(Col_Year\), metadataColumnFlags,",
        )
        sort_columns = read("src/AppState.h").split("enum class SortColumn {", 1)[1].split("};", 1)[0]
        self.assertEqual(re.findall(r"^\s*(\w+)\s*,?\s*(?://.*)?$", sort_columns, re.M), [
            "FileName", "History", "Duration", "Format", "Size", "SampleRate", "Description",
            "Keywords", "Channels", "Category", "Artist", "Album", "DateAdded", "Loudness",
            "RMS", "TruePeak", "Cover", "BPM", "MusicalKey", "Mood", "Rating", "Similarity",
            "FilePath",
        ])

    def test_audition_heat_is_a_normal_appended_column(self):
        main = read("src/main.cpp")
        # The heat column is registered last so older physical indices stay valid.
        self.assertRegex(
            main,
            r"// Audition heat is appended last so every older physical column\n"
            r"\s+// keeps its index in saved layouts\.[\s\S]{0,400}"
            r"ImGui::TableSetupColumn\(L\(Col_AuditionHeat\), harken::results::kAuditionHeatColumnFlags,\s*\n"
            r"\s+auditionHeatWidth, 0\);",
        )
        # It is drawn as a normal cell addressed by column index, not by painting a
        # rail outside the table.
        self.assertIn("if (heatColumnVisible) {", main)
        self.assertIn("ImGui::TableSetColumnIndex(auditionHeatColumnIndex);", main)
        self.assertIn("AuditionHeatRgb(record.playCount, kUseLightResultsChrome)", main)
        self.assertIn("AuditionHeatDotRadius(heatCellWidth, listFontPx)", main)
        for removed in ("LayoutAuditionHeatRail", "auditionHeatDrawList", "heatLeftX",
                        "resultsTableOuterWidth", "auditionHeatRail"):
            with self.subTest(removed=removed):
                self.assertNotIn(removed, main)

    def test_saved_results_layout_is_imported_once_from_the_legacy_table(self):
        layout = read("src/ui/ResultsPanelLayout.h")
        self.assertIn('return browser ? "BrowserFileTableV1" : "FileTableV7";', layout)
        self.assertIn('return browser ? "BrowserFileTableV1" : "FileTableV6";', layout)
        main = read("src/main.cpp")
        self.assertIn("ImportLegacyResultsColumnSettings(resultsTableId, totalColumns, coverColumnCount);", main)
        columns = read("src/ResultsTableColumns.cpp")
        self.assertIn("ImGui::GetID(harken::results::LegacyTableName(false))", columns)
        self.assertIn("const int targetIndex = index < kResultsCoverColumnIndex + savedCoverCount", columns)
        # New trailing columns take their own defaults, never a stale saved slot.
        self.assertIn("columns[index].IsEnabled = index >= totalColumns - kResultsHeatColumnCount ? 1 : 0;", columns)

    def test_explicit_table_width_does_not_track_scrollbar_animation(self):
        main = read("src/main.cpp")
        self.assertRegex(main, r"\binnerWidth\s*=\s*minInnerWidth > availWidth \? minInnerWidth : 0\.0f;")
        self.assertIn("resultsTableInnerWidth = filePathVisible ? innerWidth : 0.0f;", main)
        self.assertRegex(main, r"BeginTransientScrollbarTable\(resultsTableName,[^\n]+, resultsTableInnerWidth\)")

    def test_heat_hover_formats_the_play_count_even_at_zero(self):
        entries = json.loads(read("locale/harken.ui.strings.json"))["entries"]
        tooltip = next((entry for entry in entries if entry["id"] == "Main_AuditionHeatTooltipFmt"), None)
        self.assertIsNotNone(tooltip)
        for language, expected in (("zh", "试听 0 次"), ("en", "Played 0 times"), ("ja", "試聴 0 回")):
            with self.subTest(language=language):
                self.assertEqual(tooltip[language] % 0, expected)

        heat_cell = read("src/main.cpp").rsplit("if (heatColumnVisible) {", 1)[1]
        hover = heat_cell.split("#if ARIS_PREVIEW_ISOLATION", 1)[0]
        self.assertIn("ImGui::Dummy(ImVec2(heatCellWidth, heatCellHeight));", hover)
        self.assertRegex(hover, r"\bheatCellWidth\s*=\s*\(std::max\)\(\(std::min\)\(")
        self.assertRegex(
            hover,
            r"\bheatCellHeight\s*=\s*harken::results::AuditionHeatCellHeight\(\s*"
            r"actualRowHeight,\s*listCellPadY\s*\);",
        )
        self.assertIn("L(Main_AuditionHeatTooltipFmt), record.playCount);", hover)
        self.assertIn('ImGui::SetTooltip("%s", heatTooltip);', hover)


if __name__ == "__main__":
    unittest.main()
