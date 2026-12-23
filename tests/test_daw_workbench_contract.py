from pathlib import Path
import json


ROOT = Path(__file__).resolve().parents[1]


def main() -> None:
    locale = json.loads((ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8"))
    titles = {entry["id"]: entry["zh"] for entry in locale["entries"]}
    assert titles["ReaperProject_Workbench"] == "DAW 工作台"

    view = (ROOT / "src/clippackage/TrackView.cpp").read_text(encoding="utf-8")
    assert 'constexpr char moduleId[] = "mod-clip-tracks";' in view
    assert "ImGui::Button(L(ReaperProject_Send))" not in view, "remove temporary top send button"
    assert "DrawSendToDAWWidget(state," in view, "reuse the native audio send capsule"

    content = view.split("void RenderTrackWindowContent(AppState& state)", 1)[1]
    content = content.split("static void DrawProjectWorkbench(AppState& state) {", 1)[0]
    assert "DrawDraftMenuBar(state, workbench)" in content
    assert content.index("DrawDraftMenuBar(state, workbench)") < content.index("DrawProjectWorkbench(state)")
    project = view.split("static void DrawProjectWorkbench(AppState& state) {", 1)[1]
    assert "DrawDraftTimeline(state, native.view," in project, "native projects use the same editor timeline"
    assert "native.Run(state, NativeAction::Send," in project, "native send must wait on the edited revision"


if __name__ == "__main__":
    main()
