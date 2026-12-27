"""The Mac host must feed fresh ImGui input to the shared focus ring every frame."""

from pathlib import Path
import re


def test_macos_updates_focus_once_after_new_frame_before_widgets():
    host = Path(__file__).resolve().parents[1] / "src/platform/macos_app_host.mm"
    source = host.read_text(encoding="utf-8")
    start = source.index("- (void)renderFrame {")
    frame = source[start:source.index("\n}", start)]
    frame = re.sub(r"//[^\n]*|/\*.*?\*/", "", frame, flags=re.S)
    tracker = "aura::ui::focus::UpdateFocusTracker();"
    assert frame.count(tracker) == 1
    after_input = frame.split("ImGui::NewFrame();", 1)[1].lstrip()
    assert after_input.startswith(tracker)
    assert "RenderUI(state);" in after_input
