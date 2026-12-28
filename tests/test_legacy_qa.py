"""Exercise the old checkers, never a desktop, an EXE or a user's library."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import time

import pytest
from PIL import Image

from tools import run_public_checks
from tools.public_repo_manifest import is_public_path

ROOT = Path(__file__).resolve().parents[1]
INDEX = "docs/behavior/legacy-qa-checklist.md"
BROWSER = "tools/qa_folder_browser_contract.py"
BAND = "tools/qa_eq_band_mode.py"
STATE = "tools/qa_eq_state_separation.py"
COVER = "tools/qa_cover_wall_stability.py"
INFO = "tools/qa_info_family_themes.py"
# This allowlist is code. The checklist and file discovery never select executables.
OFFLINE = {BROWSER, BAND, STATE, COVER, INFO}


def test_inventory_and_offline_selection_are_in_sync():
    tracked = subprocess.check_output(
        ["git", "ls-files", "-z", "--", ":(glob)**/qa_*.py"], cwd=ROOT
    ).decode("utf-8").split("\0")
    paths = set(tracked) - {""}
    assert paths and is_public_path(INDEX)
    catalog = {}
    for line in (ROOT / INDEX).read_text(encoding="utf-8").splitlines():
        if not line.startswith("| `"):
            continue
        name, kind, reason = [cell.strip() for cell in line.strip("|").split("|")]
        path = name.strip("`")
        assert path not in catalog, path
        assert kind in {"自动", "真机", "过期"} and reason, line
        catalog[path] = kind
    assert set(catalog) == paths
    assert {p for p, kind in catalog.items() if kind == "自动"} == OFFLINE
    assert all(is_public_path(path) for path in OFFLINE)


def test_public_checks_run_the_offline_suite_and_propagate_failure(monkeypatch, capsys):
    commands = []

    def execute(args, **kwargs):
        commands.append(args)
        return subprocess.CompletedProcess(args, 7 if "tests/test_legacy_qa.py" in args else 0)

    monkeypatch.setattr(run_public_checks.subprocess, "run", execute)
    assert run_public_checks.main() == 7
    assert sum("tests/test_legacy_qa.py" in args for args in commands) == 1
    assert any("tools/check_release_compliance.py" in args for args in commands)
    assert any("tests/test_public_workflow_closure.py" in args for args in commands)


def invoke(work, script, *args, expected=0):
    assert script in OFFLINE
    start = time.perf_counter()
    result = subprocess.run(
        [sys.executable, "-E", "-B", str(ROOT / script), *map(str, args)],
        cwd=work, stdin=subprocess.DEVNULL, capture_output=True, timeout=12,
    )
    print(f"legacy-qa {script} exit={result.returncode} expected={expected} "
          f"seconds={time.perf_counter() - start:.3f}", flush=True)
    assert result.returncode == expected, (result.stdout, result.stderr)
    return result


def test_folder_browser_current_checkout(tmp_path):
    result = invoke(tmp_path, BROWSER)
    assert b"Folder Browser contract checks passed" in result.stdout
    assert b"PASS: Browser search filters the lower system tree" in result.stdout


def write_json(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")


@pytest.mark.parametrize("script", [BAND, STATE])
def test_eq_analysis_accepts_distinct_colors_rejects_merges_and_stale_frames(tmp_path, script):
    # Controlled analyzer inputs, never presented as a capture from a running app.
    black, white, yellow = [0, 0, 0, 255], [255] * 4, [255, 255, 0, 255]
    results = []
    for frame, mode in enumerate(("pass", "notch", "bypass")):
        results.append(dict(theme=2, scenario=mode, frame=frame))
        ink, surface = (white, black) if mode == "bypass" else (black, white)
        rows = [dict(id=key, fg=ink, bg=surface) for key in ("eq.label", "eq.mode")]
        rows += [dict(id="eq.frequency", bg=black),
                 dict(id="eq.center", bg=yellow if mode == "notch" else white)]
        write_json(tmp_path / f"2-{mode}.json", dict(theme=2, schema=2, frame=frame, checks=rows))
    write_json(tmp_path / "report.json", dict(identity="synthetic", results=results))

    def check(expected):
        output = tmp_path / f"result-{expected}.json"
        invoke(tmp_path, script, "--audit-dir", tmp_path, "--output", output, expected=expected)
        if expected == 2:
            assert not output.exists()
            return
        report = json.loads(output.read_text(encoding="utf-8"))
        assert report["identity"] == "synthetic"
        assert report["pass"] is (expected == 0)
        assert len(report["checks"]) == (3 if script == BAND else 10)
        failures = [row for row in report["checks"] if not row["pass"]]
        if not expected:
            assert not failures
        elif script == BAND:
            assert [row["name"] for row in failures] == ["pass vs notch band color"]
        else:
            assert [(row["control"], row["check"]) for row in failures] == [
                ("eq.mode", "notch vs bypass surface")
            ]

    check(0)
    path = tmp_path / "2-notch.json"
    original = path.read_text(encoding="utf-8")
    bad = json.loads(original)
    target = "eq.center" if script == BAND else "eq.mode"
    row = next(row for row in bad["checks"] if row["id"] == target)
    if script == BAND:
        row["bg"] = white
    else:
        # Keep the text legible while losing the distinction from bypass.
        row.update(fg=white, bg=black)
    write_json(path, bad)
    check(1)
    bad = json.loads(original)
    bad["frame"] += 100
    write_json(path, bad)
    check(2)


def test_cover_wall_audit_only(tmp_path):
    from test_qa_cover_wall_stability import prepare_capture

    profile = tmp_path / "profile"
    profile.mkdir()
    output, runtime = prepare_capture(profile)
    args = ("--audit-only", "--exe", tmp_path / "not-installed.exe",
            "--isolation-root", tmp_path, "--output", output)
    invoke(tmp_path, COVER, *args)
    audit = json.loads((output / "pixel-audit.json").read_text(encoding="utf-8"))
    assert audit["passed"] and audit["cases"][0]["frames"] == 24
    frame = runtime / "capture-10.ppm"
    with Image.open(frame) as image:
        changed = image.copy()
    changed.putpixel((60, 70), (255, 0, 0))
    changed.save(frame)
    invoke(tmp_path, COVER, *args, expected=1)
    report = json.loads((output / "report.json").read_text(encoding="utf-8"))
    assert report["passed"] is False and "Cover pixels changed" in report["error"]


def test_info_audit_only(tmp_path):
    from test_info_family_theme_audit import prepare_crops

    args = ("--audit-only", "--output", tmp_path)
    for color, count, expected in [(None, 24, 0), ((17, 23, 31), 0, 1)]:
        write_json(tmp_path / "report.json", prepare_crops(tmp_path, color, count))
        invoke(tmp_path, INFO, *args, expected=expected)
        audit = json.loads((tmp_path / "contrast-samples.json").read_text(encoding="utf-8"))
        assert audit["checks"] and bool(audit["failed"]) is bool(expected)
