"""Check the results list does not re-lay-out every frame and the heat dot hint.

Runs the pinned isolated package, reads the real results-table geometry for 60
frames, compares consecutive captured frames of the list area, then rests the
pointer on every heat cell and reads the hint text the app would show.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import time
from pathlib import Path

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver

HEAT_NAMES = ("试听热度", "Audition Heat", "試聴頻度")
COUNTS = ("0", "12", "55", "110", "210", "1100")
LIGHT_THEME, DARK_THEME = 3, 0


def stop_stale_instances(exe: Path, root: Path) -> None:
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
            if win32process.GetModuleFileNameEx(handle, 0).lower() == target:
                win32process.TerminateProcess(handle, 1)
        except Exception:
            pass
        finally:
            win32api.CloseHandle(handle)
    (root / "profile/runtime/qa_cmd.json").unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    exe, root, out = Path(args.exe).resolve(), Path(args.root).resolve(), Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)
    stop_stale_instances(exe, root)
    driver = Driver(root / "profile/runtime", out)
    report = {"exe": str(exe), "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(), "checks": []}

    def check(label, ok, **details):
        report["checks"].append(dict(case=label, ok=bool(ok), **details))
        print(("PASS " if ok else "FAIL ") + label, flush=True)
        if not ok:
            raise AssertionError(f"{label}: {json.dumps(details, ensure_ascii=False)[:600]}")

    def command(**payload):
        return driver.command(payload)

    def state():
        return command(cmd="get_state")

    def results():
        return command(cmd="results_table")

    def theme(value):
        command(cmd="set_theme", theme=value)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if state().get("theme") == value:
                time.sleep(0.5)
                return
            time.sleep(0.1)
        raise AssertionError("theme did not apply")

    def pointer(x, y):
        command(cmd="theme_schedule", action="pointer", phase="hover", x=x, y=y)

    from PIL import Image, ImageChops

    def frame_diff(paths, crop):
        diffs = []
        images = []
        for path in paths:
            with Image.open(path) as image:
                image.load()
                images.append(image.convert("RGB").crop(crop))
        for a, b in zip(images, images[1:]):
            delta = ImageChops.difference(a, b)
            diffs.append(sum(1 for pixel in delta.getdata() if sum(pixel) > 18))
        return diffs

    desktop = PrivateDesktop()
    process = None
    try:
        process, pid = desktop.start(exe)
        identity = command(cmd="magic_eq_identity", timeout=120)
        assert identity["pid"] == pid, identity
        assert Path(identity["isolation_root"]).resolve() == root.resolve(), identity
        wait_state(driver, lambda s: s["main_ui_ready"], "main UI ready", 120)
        command(cmd="dock_viewport", width=1680, height=980)
        time.sleep(1.6)
        theme(LIGHT_THEME)
        command(cmd="results_table", scroll_x=5000.0)
        time.sleep(0.6)

        # 1. The table geometry must not move between frames.
        samples = []
        for _ in range(60):
            value = results()
            samples.append((round(value["inner_width"], 2), round(value["outer_width"], 2),
                            round(value["scroll_max_x"], 2), round(value["scroll_x"], 2)))
            time.sleep(0.02)
        unique = sorted(set(samples))
        check("the results table keeps one stable content width across 60 frames",
              len({s[0] for s in samples}) == 1 and len({s[2] for s in samples}) == 1,
              unique=unique[:6], frames=len(samples))

        # 2. Consecutive frames of the list area must be identical.
        value = results()
        crop = (int(value["outer_x0"]) + 2, int(value["rows"][0]["y0"]) - 24,
                int(value["outer_x1"]) - 2, int(value["rows"][-1]["y1"]) + 12)
        captures = []
        for index in range(5):
            path = out / f"stable-light-{index}.png"
            capture(driver, path)
            captures.append(path)
            time.sleep(0.1)
        diffs = frame_diff(captures, crop)
        check("the idle list repaints identical pixels", not any(diffs), diffs=diffs, crop=crop)

        # 3. Same while scrolled horizontally and in the dark theme.
        command(cmd="results_table", scroll_x=0.0)
        time.sleep(0.5)
        theme(DARK_THEME)
        time.sleep(0.4)
        captures = []
        for index in range(5):
            path = out / f"stable-dark-{index}.png"
            capture(driver, path)
            captures.append(path)
            time.sleep(0.1)
        diffs = frame_diff(captures, crop)
        check("the idle list repaints identical pixels in the dark theme", not any(diffs), diffs=diffs)
        theme(LIGHT_THEME)
        time.sleep(0.4)

        # 4. Resting on each heat cell must show the play count.
        value = results()
        heat = next(c for c in value["columns"] if c["name"] in HEAT_NAMES)
        command(cmd="results_table", scroll_x=5000.0)
        time.sleep(0.5)
        value = results()
        heat = next(c for c in value["columns"] if c["name"] in HEAT_NAMES)
        row_height = value["row_height"] or 28
        cell = value["heat_cell"]
        cell_x = (cell[0] + cell[2]) * 0.5
        # The probe reports the last drawn heat cell; walk one row above it too so
        # the blank (0 plays) band is covered.
        hovers = [(row["y0"] + row["y1"]) * 0.5 for row in value["rows"]]
        hovers = [y for y in hovers if 8.0 <= y <= 940.0]
        hints = []
        for y in hovers:
            pointer(cell_x, y)
            time.sleep(0.9)
            hinted = results()["heat_tooltip"]
            if hinted and hinted not in hints:
                hints.append(hinted)
        expected = {f"试听 {count} 次" for count in COUNTS}
        check("resting on a heat cell shows 试听 N 次 for every play-count band",
              set(hints) == expected, hints=hints, expected=sorted(expected))

        # 5. Keep one frame with the hint visible for the report.
        pointer((heat["x0"] + heat["x1"]) * 0.5,
                (value["rows"][3]["y0"] + value["rows"][3]["y1"]) * 0.5)
        time.sleep(1.1)
        capture(driver, out / "tooltip-light.png")
        theme(DARK_THEME)
        time.sleep(0.6)
        capture(driver, out / "tooltip-dark.png")
        theme(LIGHT_THEME)
    finally:
        if process is not None:
            time.sleep(0.4)
            try:
                command(cmd="info_edit_input", action="tray_exit")
            except Exception:
                pass
            time.sleep(2.5)
            import win32process
            try:
                win32process.TerminateProcess(process, 0)
            except Exception:
                pass
        desktop.close()
    (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({"checks": len(report["checks"])}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
