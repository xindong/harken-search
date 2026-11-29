"""Contract: the transport-effect group card never paints over the body scrollbar.

ImGui renders a child's scrollbar with the child's own window decorations, before
any of that frame's body content, so a card that bleeds past the content column
covers the drag track. This contract keeps the card fill clear of the gutter and
keeps its vertical clipping (a short or scrolled body must not paint the card over
the search row or the footer).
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


class SettingsTransportGroupCardLayerTests(unittest.TestCase):
    def test_card_bleed_collapses_while_the_body_scrolls(self) -> None:
        group = _transport_group()
        self.assertIn("ScrollbarSizes.x>0.f", group)
        self.assertIn("cardBleed", group)
        # A fixed bleed would reach past the content column and cover the gutter.
        self.assertNotIn("groupRight+14.f", group)
        self.assertNotIn("groupMin.x-14.f", group)

    def test_card_edges_use_the_measured_bleed(self) -> None:
        group = _transport_group()
        self.assertIn("groupMin.x-cardBleed", group)
        self.assertIn("groupRight+cardBleed", group)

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
