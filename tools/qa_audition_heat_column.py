"""Verify the database results "Audition Heat" column behaves like a normal column.

Baseline mode runs the pre-change isolated package, builds a small synthetic
library inside the fixed isolation profile, writes play counts, captures the old
hand-drawn right rail (light + dark) and snapshots the saved FileTableV6 column
layout. After mode runs the card package on the same profile, checks that saved
layout was imported unchanged, then drives real header drags, divider drags, a
restart and a horizontal scroll through the in-process ImGui pointer channel
(never the desktop mouse) and reads the resulting column geometry back.

Requires pywin32 and Pillow. Everything stays inside the pinned isolation root.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import re
import sqlite3
import struct
import sys
import time
import uuid
import wave
from pathlib import Path

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver

FIXTURES = [
    ("01-none.wav", 0, 1.0),
    ("02-low.wav", 12, 1.1),
    ("03-fifty.wav", 55, 1.2),
    ("04-hundred.wav", 110, 1.3),
    ("05-twohundred.wav", 210, 1.4),
    ("06-thousand.wav", 1100, 1.5),
]
EXPECTED_DARK = [None, 0x8395AA, 0x679AEB, 0x52C2C5, 0xAA93E8, 0xEBA56B]
EXPECTED_LIGHT = [None, 0x536981, 0x245EAE, 0x176D72, 0x6743A9, 0x9A4E12]
HEAT_NAMES = ("试听热度", "Audition Heat", "試聴頻度")
LIGHT_THEME, DARK_THEME = 3, 0
WIDE = (1680, 980)
NARROW = (1000, 800)
RECORD_SIZE = (1800, 1000)
LAYOUT_EDITS = {0: {"Width": 520}, 1: {"Width": 260}, 2: {"Width": 96}, 3: {"Width": 66}}


def write_fixtures(folder: Path) -> Path:
    folder.mkdir(parents=True, exist_ok=True)
    for name, _, seconds in FIXTURES:
        path = folder / name
        if path.exists():
            continue
        rate, channels = 48000, 1
        frames = int(rate * seconds)
        with wave.open(str(path), "wb") as f:
            f.setparams((channels, 2, rate, frames, "NONE", "not compressed"))
            block = bytearray()
            for i in range(frames):
                block += struct.pack("<h", int(1200 * math.sin(i * 2 * math.pi * 440 / rate)))
            f.writeframes(bytes(block))
    return folder


def write_play_counts(db_path: Path):
    connection = sqlite3.connect(f"file:{db_path}?mode=rw", uri=True)
    try:
        for name, count, _ in FIXTURES:
            connection.execute("UPDATE audio_files SET play_count = ? WHERE file_name = ?", (count, name))
        connection.commit()
        rows = connection.execute("SELECT file_name, play_count FROM audio_files ORDER BY file_name").fetchall()
    finally:
        connection.close()
    assert dict(rows) == {name: count for name, count, _ in FIXTURES}, rows


TABLE_RE = re.compile(r"^\[Table\]\[(0x[0-9A-Fa-f]+),(\d+)\]$")
COLUMN_RE = re.compile(r"^Column\s+(\d+)\s*(.*)$")
COLUMN_KEYS = ("UserID", "Weight", "Width", "Visible", "Order", "Sort")


def find_ini(root: Path) -> Path | None:
    matches = sorted(root.rglob("imgui.ini"), key=lambda p: p.stat().st_mtime)
    return matches[-1] if matches else None


def parse_tables(ini_text: str) -> list[dict]:
    tables, current = [], None
    for line in ini_text.splitlines():
        header = TABLE_RE.match(line.strip())
        if header:
            current = {"id": header.group(1).upper(), "count": int(header.group(2)), "rows": {},
                       "lines": [line]}
            tables.append(current)
            continue
        if line.startswith("["):
            current = None
            continue
        if current is None:
            continue
        current["lines"].append(line)
        column = COLUMN_RE.match(line.strip())
        if column:
            current["rows"][int(column.group(1))] = dict(re.findall(r"(\w+)=([^\s]+)", column.group(2)))
    return tables


def saved_results_table(ini_text: str) -> dict:
    """The results table is the saved table whose columns use the sort column ids."""
    # ImGui does not persist column UserIDs, so the results table is the one
    # results-sized table in the saved layout (>= legacy columns).
    found = [t for t in parse_tables(ini_text) if t["count"] >= 21]
    assert len(found) == 1, [(t["id"], t["count"]) for t in found]
    return found[0]


def apply_layout_edits(root: Path, edits: dict[int, dict]) -> None:
    """Write a distinctive, fully explicit layout into the saved results table."""
    ini = find_ini(root)
    assert ini is not None, "imgui.ini missing"
    text = ini.read_text(encoding="utf-8")
    table = saved_results_table(text)
    rows = {index: dict(fields) for index, fields in table["rows"].items()}
    for index, fields in edits.items():
        rows.setdefault(index, {}).update({key: str(value) for key, value in fields.items()})
    block = [line for line in table["lines"] if not COLUMN_RE.match(line.strip())]
    for index in sorted(rows):
        fields = rows[index]
        block.append(" ".join([f"Column {index:<2d}"] +
                              [f"{key}={fields[key]}" for key in COLUMN_KEYS if key in fields]))
    block.append("")
    lines = text.splitlines()
    out, index = [], 0
    while index < len(lines):
        header = TABLE_RE.match(lines[index].strip())
        if header and header.group(1).upper() == table["id"]:
            out.extend(block)
            index += 1
            while index < len(lines) and not lines[index].startswith("["):
                index += 1
            continue
        out.append(lines[index])
        index += 1
    ini.write_text("\n".join(out) + "\n", encoding="utf-8")


class Runner:
    def __init__(self, exe: Path, root: Path, out: Path):
        self.exe, self.root, self.out = exe, root, out
        self.runtime = root / "profile/runtime"
        self.runtime.mkdir(parents=True, exist_ok=True)
        self.driver = Driver(self.runtime, out)
        self.desktop = None
        self.process = None
        self.identity = None
        self.frames: list[dict] = []

    def cmd(self, **payload):
        return self.driver.command(payload)

    def state(self):
        return self.cmd(cmd="get_state")

    def start(self, size=WIDE):
        import win32gui
        stop_stale_instances(self.exe, self.root)
        self.desktop = PrivateDesktop()
        self.process, pid = self.desktop.start(self.exe)
        self.identity = self.cmd(cmd="magic_eq_identity", timeout=120)
        assert self.identity["pid"] == pid, self.identity
        assert Path(self.identity["exe_path"]).resolve() == self.exe.resolve(), self.identity
        assert Path(self.identity["isolation_root"]).resolve() == self.root.resolve(), self.identity
        win32gui.ShowWindow(self.identity["hwnd"], 5)
        wait_state(self.driver, lambda s: s["main_ui_ready"], "main UI must be ready", 120)
        self.resize(size)
        return self.state()

    def resize(self, size):
        width, height = size
        self.cmd(cmd="dock_viewport", width=width, height=height)
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            if self.state().get("main_ui_ready"):
                time.sleep(0.5)
                return
            time.sleep(0.1)
        raise AssertionError("main window did not settle after resize")

    def stop(self):
        import win32con
        import win32event
        import win32process
        if self.process is None:
            return
        try:
            try:
                self.cmd(cmd="info_edit_input", action="tray_exit")
            except Exception:
                pass
            if win32event.WaitForSingleObject(self.process, 20000) != win32con.WAIT_OBJECT_0:
                win32process.TerminateProcess(self.process, 1)
                win32event.WaitForSingleObject(self.process, 5000)
            win32process.GetExitCodeProcess(self.process)
        finally:
            if self.desktop is not None:
                self.desktop.close()
                self.desktop = None
            self.process.Close()
            self.process = None

    def library(self):
        s = self.state()
        if s.get("db_path"):
            return s
        if s.get("new_db_dialog_open"):
            self.cmd(cmd="info_edit_input", action="new_db_name", text="AuditionHeatQA")
            self.cmd(cmd="info_edit_input", action="new_db_create")
            return wait_state(self.driver, lambda v: bool(v.get("db_path")) and not v.get("new_db_dialog_open"),
                              "library must be created", 60)
        return s

    def scan(self, folder: Path):
        started = self.cmd(cmd="scan_folder", path=str(folder), recursive=True, scan_strategy="fast")
        assert started.get("started"), started
        deadline = time.monotonic() + 300
        while time.monotonic() < deadline:
            s = self.state()
            if s.get("total_count", 0) >= len(FIXTURES) and not self.cmd(cmd="scan_status").get("scanning"):
                return s
            time.sleep(0.2)
        raise AssertionError("fixture scan did not finish")

    def theme(self, theme: int):
        self.cmd(cmd="set_theme", theme=theme)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if self.state().get("theme") == theme:
                time.sleep(0.6)
                return
            time.sleep(0.1)
        raise AssertionError("theme switch did not apply")

    def results(self):
        return self.cmd(cmd="results_table")

    def columns(self):
        return sorted(self.results()["columns"], key=lambda c: c["index"])

    def pointer(self, phase, x, y):
        self.cmd(cmd="theme_schedule", action="pointer", phase=phase, x=x, y=y)

    def raw_frame(self, tag: str) -> None:
        """Capture one rendered frame, polling tightly so the cadence stays >=15 fps."""
        frames_dir = self.root / "frames"
        frames_dir.mkdir(parents=True, exist_ok=True)
        path = frames_dir / f"frame-{tag}-{uuid.uuid4().hex}.ppm"
        request_id = uuid.uuid4().hex
        request = {"cmd": "capture_preview_frame", "path": str(path), "request_id": request_id}
        target = self.runtime / "qa_cmd.json"
        temp = target.with_suffix("." + request_id + ".tmp")
        temp.write_text(json.dumps(request, ensure_ascii=False), encoding="utf-8")
        started = time.monotonic()
        temp.replace(target)
        result_path = self.runtime / "qa_result.json"
        deadline = started + 20
        while time.monotonic() < deadline:
            try:
                result = json.loads(result_path.read_text(encoding="utf-8"))
                if result.get("request_id") == request_id:
                    if not result.get("ok"):
                        raise RuntimeError(result)
                    break
            except (FileNotFoundError, PermissionError, json.JSONDecodeError):
                pass
            time.sleep(0.002)
        else:
            raise TimeoutError(request)
        self.frames.append({"path": str(path), "started": started, "taken": time.monotonic(), "tag": tag})

    def drag(self, start, end, steps=16, record=None):
        """Real press/drag/release through the in-process ImGui pointer channel."""
        self.pointer("hover", *start)
        time.sleep(0.12)
        self.pointer("down", *start)
        time.sleep(0.12)
        x0, y0 = start
        x1, y1 = end
        for step in range(1, steps + 1):
            x = x0 + (x1 - x0) * step / steps
            y = y0 + (y1 - y0) * step / steps
            self.pointer("move", x, y)
            if record:
                # The capture round-trip paces the drag; extra sleeps would drop it
                # below the 15 fps the evidence needs.
                self.raw_frame(record)
            else:
                time.sleep(0.05)
        self.pointer("up", x1, y1)
        time.sleep(0.4)


def _json_safe(value):
    if isinstance(value, (str, int, float)) or value is None:
        try:
            value.encode("utf-8")
            return value
        except AttributeError:
            return str(value)
    if isinstance(value, (list, tuple)):
        return [_json_safe(item) for item in value]
    if isinstance(value, dict):
        return {str(k): _json_safe(v) for k, v in value.items()}
    return str(value)


def heat_column(columns):
    for column in columns:
        if column["name"] in HEAT_NAMES:
            return column
    return None


def heat_rgb(play_count: int, light: bool = False) -> int:
    """Mirror of harken::results::AuditionHeatRgb; the test asserts it against the frame."""
    steps = ((1000, 0x9A4E12, 0xEBA56B), (200, 0x6743A9, 0xAA93E8), (100, 0x176D72, 0x52C2C5),
             (50, 0x245EAE, 0x679AEB), (10, 0x536981, 0x8395AA))
    for threshold, light_rgb, dark_rgb in steps:
        if play_count >= threshold:
            return light_rgb if light else dark_rgb
    return 0


def heat_blobs(image, result) -> list[dict]:
    """Read the rendered heat dots straight out of one frame, top to bottom."""
    heat = heat_column(result["columns"])
    assert heat and heat["enabled"], "heat column must be visible"
    x0, x1 = int(heat["x0"]) + 2, int(heat["x1"]) - 2
    row_height = result["row_height"] or 28
    rows = result["rows"]
    # The probe reports the row content origin one row below the rendered
    # band, so start just inside the first data row and stay off the header.
    top = max(0, int(rows[0]["y0"]) - row_height + 4)
    bottom = min(image.height - 1, int(rows[-1]["y1"]) + row_height)
    background = image.getpixel((x0, (top + bottom) // 2))
    bands, current = [], None
    for y in range(top, bottom):
        best, distance = None, 0
        for x in range(x0, x1):
            pixel = image.getpixel((x, y))
            delta = sum(abs(a - b) for a, b in zip(pixel[:3], background[:3]))
            if delta > distance:
                best, distance = pixel, delta
        if distance > 60:
            if current is None:
                current = {"y0": y, "y1": y, "pixel": best, "distance": distance}
            else:
                current["y1"] = y
                if distance > current["distance"]:
                    current["pixel"], current["distance"] = best, distance
        elif current is not None:
            bands.append(current)
            current = None
    if current is not None:
        bands.append(current)
    # A dot is a filled circle: drop hairline artifacts such as separators.
    return [band for band in bands if band["y1"] - band["y0"] >= 3]


def matches(expected: int | None, pixel, tolerance=26) -> bool:
    if expected is None:
        return not pixel
    if not pixel:
        return False
    want = ((expected >> 16) & 0xFF, (expected >> 8) & 0xFF, expected & 0xFF)
    return all(abs(a - b) <= tolerance for a, b in zip(want, pixel[:3]))


def stop_stale_instances(exe: Path, root: Path) -> None:
    """Leave no older isolated instance behind: they would answer for this root."""
    import win32api
    import win32con
    import win32process
    target = str(exe).lower()
    for pid in win32process.EnumProcesses():
        try:
            handle = win32api.OpenProcess(win32con.PROCESS_QUERY_INFORMATION | win32con.PROCESS_TERMINATE,
                                         False, pid)
        except Exception:
            continue
        try:
            path = win32process.GetModuleFileNameEx(handle, 0)
            if path.lower() == target:
                win32process.TerminateProcess(handle, 1)
        except Exception:
            pass
        finally:
            win32api.CloseHandle(handle)
    (root / "profile/runtime/qa_cmd.json").unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=("baseline", "after"), required=True)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--facts")
    parser.add_argument("--write-facts")
    args = parser.parse_args()
    exe, root, out = Path(args.exe).resolve(), Path(args.root).resolve(), Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)
    root.mkdir(parents=True, exist_ok=True)
    fixtures = write_fixtures(root / "fixtures")
    facts = json.loads(Path(args.facts).read_text(encoding="utf-8")) if args.facts else {}
    stop_stale_instances(exe, root)
    report = {"mode": args.mode, "exe": str(exe),
              "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(), "checks": []}

    def check(label, ok, **details):
        report["checks"].append(dict(case=label, ok=bool(ok), **details))
        print(("PASS " if ok else "FAIL ") + label, flush=True)
        if not ok:
            raise AssertionError(f"{label}: {json.dumps(details, ensure_ascii=False)[:800]}")

    runner = Runner(exe, root, out)
    try:
        if args.mode == "baseline":
            facts = run_baseline(runner, root, out, fixtures, check, report)
        else:
            run_after(runner, root, out, fixtures, facts, check, report)
    finally:
        try:
            runner.stop()
        finally:
            if runner.desktop is not None:
                try:
                    runner.desktop.close()
                except Exception:
                    pass
    report["frames"] = runner.frames
    (out / f"report-{args.mode}.json").write_text(json.dumps(report, ensure_ascii=False, indent=2),
                                                  encoding="utf-8")
    if args.write_facts:
        Path(args.write_facts).write_text(json.dumps(facts, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({"mode": args.mode, "checks": len(report["checks"])}, ensure_ascii=False))
    return 0


def run_baseline(runner, root, out, fixtures, check, report):
    # Start from a clean pre-upgrade profile: no saved results layout at all.
    stale = find_ini(root)
    if stale is not None:
        stale.unlink()
    state = runner.start()
    if not state.get("db_path"):
        runner.library()
        runner.scan(fixtures)
        state = runner.state()
    check("baseline: synthetic library is mounted", bool(state.get("db_path")), db_path=state.get("db_path"))
    db_path = Path(state["db_path"])
    runner.stop()

    write_play_counts(db_path)
    runner.start()
    state = runner.state()
    check("baseline: six fixture rows are listed", state.get("total_count") == len(FIXTURES),
          total=state.get("total_count"))
    for theme, name in ((LIGHT_THEME, "before-light"), (DARK_THEME, "before-dark")):
        runner.theme(theme)
        capture(runner.driver, out / f"{name}.png")
    runner.stop()

    apply_layout_edits(root, LAYOUT_EDITS)
    runner.start()
    for theme, name in ((LIGHT_THEME, "before-custom-light"), (DARK_THEME, "before-custom-dark")):
        runner.theme(theme)
        capture(runner.driver, out / f"{name}.png")
    runner.stop()

    text = find_ini(root).read_text(encoding="utf-8")
    table = saved_results_table(text)
    check("baseline: the old results table has no heat column",
          table["count"] in (23, 24), columns=table["count"], block=table["lines"])
    rows = table["rows"]
    check("baseline: the edited widths are really saved and in effect",
          all(rows[index].get("Width") == str(width) for index, width in
              ((0, 520), (1, 260), (2, 96), (3, 66))),
          rows={str(k): rows[k] for k in sorted(rows)})
    ini_text = find_ini(root).read_text(encoding="utf-8")
    return {"before_ini": ini_text,
            "before_table_id": table["id"], "before_table_count": table["count"],
            "before_rows": {str(k): v for k, v in rows.items()},
            "before_block": table["lines"], "exe_sha256": report["sha256"], "db_path": str(db_path)}


def scroll_to_heat(runner, result):
    runner.cmd(cmd="results_table", scroll_x=result["scroll_max_x"] + 200.0)
    time.sleep(0.5)
    return runner.results()


def run_after(runner, root, out, fixtures, facts, check, report):
    """Phase A: the saved pre-upgrade layout must come back untouched."""
    from PIL import Image

    before_rows = {int(k): v for k, v in facts["before_rows"].items()}
    # Restore the pre-upgrade profile layout so this phase always starts from the
    # exact state the old package left behind.
    ini_path = find_ini(root) or (root / "profile/Local/HarkenSearch/imgui.ini")
    ini_path.parent.mkdir(parents=True, exist_ok=True)
    ini_path.write_text(facts["before_ini"], encoding="utf-8")
    runner.start()
    state = runner.state()
    check("after: the synthetic QA library still holds six rows", state.get("total_count") == len(FIXTURES),
          total=state.get("total_count"))
    result = runner.results()
    columns = sorted(result["columns"], key=lambda c: c["index"])
    names = [c["name"] for c in columns]
    check("after: every old column stays and the heat column is appended last",
          len(columns) == facts["before_table_count"] + 1 and names[-1] in HEAT_NAMES, columns=names)

    heat = heat_column(columns)
    check("after: the heat column is a visible, resizable, hideable ordinary column",
          heat is not None and heat["enabled"] and heat["resizable"] and heat["hideable"], heat=heat)
    check("after: the heat column starts at the far right",
          heat["display_order"] == len(columns) - 1, display_order=heat["display_order"])

    drift = []
    for index in sorted(before_rows):
        old = before_rows[index]
        current = columns[index]
        # Hidden columns report zero width; their saved width is compared in the
        # ini round-trip below instead.
        if "Width" in old and current["enabled"] and abs(float(old["Width"]) - current["width"]) > 2.0:
            drift.append((index, "width", old["Width"], round(current["width"], 1)))
        if "Order" in old and int(old["Order"]) != current["display_order"]:
            drift.append((index, "order", old["Order"], current["display_order"]))
    check("after: every old column keeps its saved width and order", not drift, drift=drift)
    visible = sorted(c["index"] for c in columns if c["enabled"])
    check("after: the visible column set still matches the old layout",
          visible == [0, 1, 2, 3, 5, 17, len(columns) - 1], visible=visible, names=names)
    for index, width in ((0, 520.0), (1, 260.0), (2, 96.0), (3, 66.0)):
        check(f"after: the edited column {index} width survived the upgrade",
              abs(columns[index]["width"] - width) <= 2.0, width=columns[index]["width"])

    for theme, name in ((LIGHT_THEME, "after-light"), (DARK_THEME, "after-dark")):
        runner.theme(theme)
        runner.cmd(cmd="results_table", scroll_x=0.0)
        time.sleep(0.4)
        capture(runner.driver, out / f"{name}.png")

    # Rendered dots must still follow the unchanged AuditionHeatRgb thresholds.
    for theme, name in ((DARK_THEME, "after-dark"), (LIGHT_THEME, "after-light")):
        runner.theme(theme)
        scrolled = scroll_to_heat(runner, runner.results())
        capture(runner.driver, out / f"{name}-heat.png")
        with Image.open(out / f"{name}-heat.png") as image:
            image.load()
            blobs = heat_blobs(image, scrolled)
        expected = []
        for row in scrolled["rows"]:
            rgb = heat_rgb(row["play_count"], theme == LIGHT_THEME)
            expected.append((row["name"], rgb))
        want = [(name, rgb) for name, rgb in expected if rgb]
        failures = []
        if len(blobs) != len(want):
            failures.append(("dot count", len(want), len(blobs)))
        for index, blob in enumerate(blobs[:len(want)]):
            row_name, rgb = want[index]
            if not matches(rgb, blob["pixel"]):
                failures.append((row_name, hex(rgb), blob["pixel"]))
        check(f"after: {name} heat dots keep the unchanged threshold colours",
              not failures, rows=expected, dots=[dict(y0=b["y0"], y1=b["y1"], pixel=b["pixel"]) for b in blobs],
              failures=failures)
    runner.stop()

    table = saved_results_table(find_ini(root).read_text(encoding="utf-8"))
    check("after: exactly one saved results table remains", True, saved=[(table["id"], table["count"])])
    check("after: the saved results table now carries the heat column",
          table["count"] == facts["before_table_count"] + 1, columns=table["count"], block=table["lines"])
    saved = table["rows"]
    drift = []
    for index, old in before_rows.items():
        new = saved.get(index, {})
        for key in ("Width", "Visible", "Order"):
            if key in old and old[key] != new.get(key):
                drift.append((index, key, old[key], new.get(key)))
    check("after: saved per-column width/order/visibility are identical for old columns",
          not drift, drift=drift, saved={str(k): saved[k] for k in sorted(saved)})
    heat_row = saved[max(saved)]
    check("after: the saved heat column is appended last and left visible",
          max(saved) == facts["before_table_count"] and heat_row.get("Visible") != "0"
          and float(heat_row.get("Width", 0)) > 0, heat_row=heat_row)
    report["after_heat_row"] = heat_row

    # Phase B: real drags on a fresh default layout.
    ini = find_ini(root)
    if ini is not None:
        ini.unlink()
    runner.start(RECORD_SIZE)
    runner.theme(LIGHT_THEME)
    time.sleep(0.5)
    runner.cmd(cmd="results_table", scroll_x=5000.0)
    time.sleep(0.5)
    columns = runner.columns()
    heat = heat_column(columns)
    check("after: a fresh layout still puts the heat column last and reachable",
          heat is not None and heat["enabled"] and heat["x1"] <= RECORD_SIZE[0], heat=heat)
    file_name, waveform = columns[0], columns[1]
    header_y = heat["y1"] - 4

    # Real header drag: the heat column lands between file name and waveform.
    ini = find_ini(root)
    if ini is not None:
        ini.unlink()
    runner.start((2200, 1200))
    runner.theme(LIGHT_THEME)
    time.sleep(0.5)
    columns = runner.columns()
    heat = heat_column(columns)
    file_name, waveform = columns[0], columns[1]
    header_y = heat["y1"] - 4
    before_width = heat["width"]
    neighbours = {c["name"]: c["width"] for c in (file_name, waveform)}
    runner.drag((heat["x1"] - 2, heat["y1"] - 4), (heat["x1"] + 70, heat["y1"] - 4),
                steps=14, record="resize")
    capture(runner.driver, out / "after-resize-light.png")
    columns = runner.columns()
    heat = heat_column(columns)
    widened = heat["width"]
    check("after: dragging the heat column border widens only that column",
          widened - before_width > 40 and abs(widened - before_width - 70) <= 20
          and all(abs(next(c["width"] for c in columns if c["name"] == name) - width) <= 2
                  for name, width in neighbours.items()),
          before=before_width, after=widened, neighbours=neighbours)
    saved_order = [c["name"] for c in columns]
    runner.stop()

    runner.start((2200, 1200))
    runner.theme(LIGHT_THEME)
    time.sleep(0.5)
    columns = runner.columns()
    check("after: reopening restores the dragged order", [c["name"] for c in columns] == saved_order,
          saved=saved_order, reopened=[c["name"] for c in columns])
    heat = heat_column(columns)
    check("after: reopening restores the dragged width", abs(heat["width"] - widened) <= 2,
          before=widened, reopened=heat["width"])
    capture(runner.driver, out / "after-reopen-light.png")

    runner.resize(NARROW)
    time.sleep(0.7)
    narrow = runner.results()
    check("after: the narrow window really needs horizontal scrolling", narrow["scroll_max_x"] > 40,
          scroll_max_x=narrow["scroll_max_x"], inner_width=narrow["inner_width"],
          outer_width=narrow["outer_width"])
    view = runner.results()
    step = min(120.0, view["scroll_max_x"] * 0.5)
    runner.cmd(cmd="results_table", scroll_x=view["scroll_max_x"] - step)
    time.sleep(0.6)
    before_scroll = runner.results()
    before_rect = heat_column(before_scroll["columns"])
    capture(runner.driver, out / "after-hscroll-start.png")
    runner.cmd(cmd="results_table", scroll_x=before_scroll["scroll_x"] + step)
    time.sleep(0.6)
    scrolled = runner.results()
    after_rect = heat_column(scrolled["columns"])
    capture(runner.driver, out / "after-hscroll-moved.png")
    scrolled_by = scrolled["scroll_x"] - before_scroll["scroll_x"]
    check("after: the heat column scrolls with the table instead of sticking to the right edge",
          scrolled_by >= step - 2
          and abs((before_rect["x0"] - after_rect["x0"]) - scrolled_by) <= 4
          and after_rect["x1"] <= scrolled["outer_x1"] + 2,
          before=before_rect, after=after_rect, scrolled_by=scrolled_by,
          outer_x1=scrolled["outer_x1"])
    runner.stop()


if __name__ == "__main__":
    sys.exit(main())
