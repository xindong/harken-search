"""The checker must detect bad observations, not merely take screenshots."""
import copy
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from ui_clip_check import check, native, run


def frame():
    return dict(page="results", viewport=[0, 0, 880, 560], controls=[], rows=3,
                table=[10, 240, 850, 329], body=[10, 280, 850, 329], pitch=48,
                first=[10, 280, 850, 328])


def failures(data):
    return [item["kind"] for item in check.inspect_frame(data, check.registry())]


def test_real_matrix_unique():
    assert len(set(check.matrix())) == 30
    assert set(check.matrix()) == {(s, w, l) for s in (100, 125, 150, 175, 200)
                                   for w in ("default", "min") for l in ("zh", "en", "ja")}


def test_header_and_scrollbar_do_not_count_as_a_visible_row():
    data = frame()
    assert failures(data) == []
    data["body"][3] = 327
    assert "no-full-row" in failures(data)
    data["body"][3] = 328
    assert failures(data) == []
    data["first"][3] = 333
    assert "no-full-row" in failures(data)


def test_overlong_translation_and_out_of_window_control():
    data = frame()
    data["controls"].append(dict(id="short-button", box=[10, 10, 60, 30],
                                 text=[10, 10, 1010, 30], label="Long " * 80))
    assert "text-outside-control" in failures(data)
    data["controls"][0].update(box=[10, 10, 920, 30], text=[10, 10, 40, 30])
    assert "control-outside-window" in failures(data)


def test_unregistered_page_is_red():
    assert "unregistered-page" in failures(dict(frame(), page="settings.999"))
    assert "settings.999" in check.coverage_errors(["results", "settings.999"], check.registry())


def test_no_whole_page_exemptions():
    rules = copy.deepcopy(check.registry())
    rules["exceptions"].append({"page": "results", "control": "*", "kind": "ellipsis-x",
                                "reason": "ignore everything"})
    with pytest.raises(ValueError):
        check.validate(rules)


def test_scroll_never_hides_horizontal_overflow_or_bad_text():
    data = dict(frame(), page="settings.1", window=[10, 10, 870, 550])
    item = dict(id="theme", region="SettingsBody", box=[28, 510, 400, 570],
                clip=[20, 60, 840, 510], scroll=320)
    data["controls"] = [item]
    assert failures(data) == []
    item["box"][2] = 880
    assert "control-outside-window" in failures(data)
    item.update(box=[28, 510, 400, 570], text=[28, 510, 401, 570])
    assert "text-outside-control" in failures(data)
    item.pop("text")
    item["scroll"] = 0
    assert "control-outside-window" in failures(data)


def test_missing_table_or_fixture_is_not_green():
    for key in ("table", "body", "pitch", "first", "rows"):
        data = frame()
        del data[key]
        assert failures(data), key


def test_ellipsis_only_applies_to_the_registered_control_and_axis_when_drawn():
    item = dict(id="value.device", box=[100, 120, 200, 147], text=[105, 120, 290, 143])
    data = dict(frame(), page="settings.2", window=[10, 10, 870, 550], controls=[item])
    assert failures(data) == ["text-outside-control"]
    item["ellipsis"] = True
    assert failures(data) == []
    item["text"][3] = 149
    assert failures(data) == ["text-outside-control"]
    item["text"][3] = 143
    item["id"] = "value.unlisted"
    assert failures(data) == ["text-outside-control"]


def test_horizontal_scroll_cannot_excuse_an_unreachable_or_tall_column():
    item = dict(id="heading.1", region="ResultsColumns", scrollX=200, scrollLeft=40,
                box=[-29, 240, 1010, 280], clip=[10, 240, 850, 329])
    data = dict(frame(), controls=[item])
    assert failures(data) == []
    for outside in ([-31, 240, 1010, 280], [-29, 240, 1011, 280], [-29, 238, 1010, 280]):
        item["box"] = outside
        assert failures(data) == ["control-outside-window"]


def test_nonzero_window_origin_and_data_row_start_matter():
    data = frame()
    data["first"] = [10, 282, 850, 330]
    assert failures(data) == ["no-full-row"]
    data = frame()
    for name in ("table", "body", "viewport", "first"):
        data[name] = [p + d for p, d in zip(data[name], (-1600, 77, -1600, 77))]
    assert failures(data) == []
    data["inner"] = [-1590, 357, -750, 404]
    assert failures(data) == ["no-full-row"]


def test_missing_registration_or_missing_capture_never_looks_clean(tmp_path):
    data = dict(frame(), image="0.png", frame=10, language=0, uiScale=1., scale=100)
    record = dict(frames=[data], pages=[])
    with pytest.raises(FileNotFoundError):
        run.evaluate(tmp_path, record, 100, "min", "zh", check.registry(), "darwin")
    record["pages"] = [1]
    with pytest.raises(ValueError, match="navigation"):
        run.evaluate(tmp_path, record, 100, "min", "zh", check.registry(), "darwin")
    record["pages"] = []
    with pytest.raises(ValueError, match="default"):
        run.evaluate(tmp_path, record, 100, "default", "zh", check.registry(), "darwin")
    with pytest.raises(ValueError, match="Missing capture"):
        run.validate_image(tmp_path, dict(page="results", image="../0.png"))


def test_refuse_normal_build_and_existing_windows_profile(tmp_path, monkeypatch):
    cache = tmp_path / "CMakeCache.txt"
    cache.write_text("HARKEN_UI_CLIP_CHECK:BOOL=OFF\n")
    with pytest.raises(ValueError, match="HARKEN_UI_CLIP_CHECK"):
        native.configuration(tmp_path)
    monkeypatch.setattr(native.sys, "platform", "win32")
    cache.write_text("HARKEN_UI_CLIP_CHECK:BOOL=ON\nARIS_PREVIEW_ISOLATION:BOOL=ON\n"
                     f"ARIS_PREVIEW_ISOLATION_ROOT:PATH={tmp_path}\n", encoding="utf-8")
    (tmp_path / "profile").mkdir()
    with pytest.raises(ValueError, match="unused"):
        native.configuration(tmp_path)


def test_marker_absence_rejects_a_stale_build(tmp_path, monkeypatch):
    monkeypatch.setattr(native.sys, "platform", "darwin")
    (tmp_path / "CMakeCache.txt").write_text("HARKEN_UI_CLIP_CHECK:BOOL=ON\n")
    exe = tmp_path / "HarkenSearch.app/Contents/MacOS/HarkenSearch"
    exe.parent.mkdir(parents=True)
    exe.write_bytes(b"no test hooks")
    with pytest.raises(ValueError, match="recorder"):
        native.configuration(tmp_path)


def test_windows_recorder_must_match_compiled_root(tmp_path, monkeypatch):
    monkeypatch.setattr(native.sys, "platform", "win32")
    isolated = tmp_path / "dedicated-windows"
    (tmp_path / "CMakeCache.txt").write_text(
        "HARKEN_UI_CLIP_CHECK:BOOL=ON\nARIS_PREVIEW_ISOLATION:BOOL=ON\n"
        f"ARIS_PREVIEW_ISOLATION_ROOT:PATH={isolated}\n", encoding="utf-8")
    exe = tmp_path / "HarkenSearch.exe"
    exe.write_bytes(b"clip-check.request\0old-root\0")
    with pytest.raises(ValueError, match="Stale"):
        native.configuration(tmp_path)
    exe.write_bytes(b"clip-check.request\0" + isolated.as_posix().encode() + b"\0")
    assert native.configuration(tmp_path) == (exe.resolve(), isolated.resolve())
    assert not isolated.exists()


def idle_status():
    box = [-600, 738, 580, 766]
    return dict(page="status", viewport=[-600, 90, 580, 850], window=box, inner=box,
                controls=[dict(id=name, clip=box, ink=[-589, 740, -507, 766])
                          for name in check.registry()["statusControls"]])


def test_status_real_200_percent_retina_loss_and_exact_fit():
    data = idle_status()
    assert failures(data) == []
    # Same measured vertical bounds as the pre-fix Chinese "database" label.
    data["controls"][0]["ink"][3] = 766.5
    issue, = check.inspect_frame(data, check.registry())
    assert (issue["kind"], issue["control"]) == ("status-ink-clipped", "database")
    assert issue["overflow"] == [0, 0, 0, 0.5]
    assert issue["limit"][3] == 766


@pytest.mark.parametrize("limiter", ["viewport", "window", "inner", "clip"])
def test_status_intersects_all_real_clips(limiter):
    data = idle_status()
    target = data["controls"][1] if limiter == "clip" else data
    target[limiter] = [-588, 741, 580, 765]
    issues = check.inspect_frame(data, check.registry())
    assert len(issues) == (1 if limiter == "clip" else 5)
    assert all(i["overflow"] == [1, 1, 0, 1] for i in issues)


def test_status_missing_duplicate_empty_or_invisible_is_never_green():
    data = idle_status()
    data["controls"].pop()
    assert failures(data) == ["missing-geometry"]
    data = idle_status()
    data["controls"].append(data["controls"][0])
    assert failures(data) == ["missing-geometry"]
    for key, value in [("ink", None), ("ink", [1, 2, 1, 3]), ("ink", [1, 2, 3, float("nan")]),
                       ("clip", [-500, 100, -400, 120])]:
        data = idle_status()
        data["controls"][-1][key] = value
        assert failures(data) == ["missing-geometry"]
    rules = check.registry()
    assert check.coverage_errors(set(rules["pages"]) - {"status"}, rules) == ["status"]
    rules["statusControls"].pop()
    with pytest.raises(ValueError, match="five text"):
        check.validate(rules)


def test_status_geometry_only_and_no_ellipsis_or_scroll_escape():
    frame_data = idle_status()
    frame_data.update(scale=200, dpi=1.25)
    assert not failures(frame_data)
    frame_data.update(scale=100, dpi=1)
    frame_data["controls"][0].update(ink=[-590, 740, 582, 765], scrollX=800, ellipsis=True)
    assert failures(frame_data) == ["status-ink-clipped"]
    rules = check.registry()
    rules["exceptions"].append(dict(page="status", control="database", kind="ellipsis-x", reason="bad"))
    with pytest.raises(ValueError, match="scope"):
        check.validate(rules)
