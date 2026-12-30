"""Contract: the transport-effect group card never paints over the body scrollbar.

ImGui renders a child's scrollbar with the child's own window decorations, before
any of that frame's body content, so a card that bleeds past the content column
covers the drag track. This contract keeps the card fill clear of the gutter and
keeps its vertical clipping (a short or scrolled body must not paint the card over
the search row or the footer).

It also keeps the card's padding: the first fix collapsed the bleed on both sides
while the body scrolled, which pressed the labels, switches and row separators
onto the grey edge (AI review 2026-11-30). The card keeps its 14 px bleed on the
left, and while the body scrolls the rows give back the same 14 px on the right.
"""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHELL = (ROOT / "src" / "SettingsDialog.inl").read_text(encoding="utf-8")


def _between(text: str, start: str, end: str) -> str:
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


def _transport_group() -> str:
    return _between(SHELL, 'if(entry.id=="transportMono"){', "ImGui::Dummy(ImVec2(0,6));")


def _draw_entry() -> str:
    return _between(SHELL, "auto drawEntry=", "const bool searching=")


class SettingsTransportGroupCardLayerTests(unittest.TestCase):
    def test_macos_keeps_a_compact_settings_popup_when_reopened(self) -> None:
        app_state = (ROOT / "src" / "AppState.h").read_text(encoding="utf-8")
        self.assertRegex(app_state, r"kMacSettingsDialogMinWidth\s*=\s*760\.f")
        sizing = _between(SHELL, "const float maxW=", "ImGui::SetNextWindowPos")
        self.assertIn("AppSettings::kMacSettingsDialogMinWidth", sizing)
        self.assertIn("std::min(520.f,maxH)", sizing)
        self.assertRegex(sizing, r"#else[\s\S]*savedW<=860 && savedH<=560[\s\S]*#endif")
        loader = _between(
            (ROOT / "src" / "AppSettingsStore.cpp").read_text(encoding="utf-8"),
            "constexpr float settingsDialogMinWidth", "state.settings.waveformPanelHeight = ParseFloat",
        )
        self.assertIn("AppSettings::kMacSettingsDialogMinWidth", loader)
        self.assertIn("settingsDialogMinWidth, 1600.0f", loader)

    def test_card_keeps_its_padding_while_the_body_scrolls(self) -> None:
        group = _transport_group()
        self.assertIn("ScrollbarSizes.x>0.f", group)
        # The left bleed is the card's padding and must never collapse.
        self.assertIn("const float cardBleed=14.f;", group)
        self.assertNotIn("cardBleed=bodyScrolls?0.f:14.f", group)
        # Only the right bleed shrinks, and only down to the content column.
        self.assertIn("cardRightBleed=bodyScrolls?0.f:cardBleed", group)
        self.assertNotIn("groupRight+14.f", group)
        self.assertNotIn("groupMin.x-14.f", group)

    def test_rows_give_back_the_right_padding_while_the_body_scrolls(self) -> None:
        group = _transport_group()
        self.assertIn("rowInset=bodyScrolls?cardBleed:0.f", group)
        # The inset has to reach the rows themselves, not just the fill.
        self.assertIn("drawEntry(row,row.id!=\"transportEQ\",rowInset)", group)
        entry = _draw_entry()
        self.assertIn("GetContentRegionAvail().x-rightInset", entry)
        self.assertIn("rightInset>0.f", entry)

    def test_card_edges_use_the_measured_bleed(self) -> None:
        group = _transport_group()
        self.assertIn("groupMin.x-cardBleed", group)
        self.assertIn("groupRight+cardRightBleed", group)

    def test_inset_separator_keeps_the_scrolling_body_clip(self) -> None:
        entry = _draw_entry()
        separator = _between(entry, "if(trailingSeparator){", "ImGui::PopID();")
        self.assertIn(
            "ImGui::PushClipRect(ImVec2(line.x-1.f,line.y-1.f),"
            "ImVec2(line.x+rowW,line.y+3.f),true);",
            separator,
        )

    def test_card_keeps_the_body_vertical_clipping(self) -> None:
        group = _transport_group()
        self.assertIn("bodyClipMin.y", group)
        self.assertIn("bodyClipMax.y", group)
        self.assertIn("PushClipRect(", group)

    def test_card_stays_behind_the_switch_rows(self) -> None:
        group = _transport_group()
        # The fill is submitted after the rows, so it still needs the background
        # channel; otherwise it would paint over the switch labels and knobs.
        self.assertIn("ChannelsSplit(2)", group)
        self.assertIn("ChannelsSetCurrent(1)", group)
        self.assertIn("ChannelsMerge()", group)

    def test_card_fill_is_not_rendered_from_the_dialog_surface(self) -> None:
        group = _transport_group()
        self.assertNotIn("settingsSurfaceDraw", group)


if __name__ == "__main__":
    unittest.main()
