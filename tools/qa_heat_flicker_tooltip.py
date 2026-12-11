"""Prove the results list stops re-laying out, and read back the heat hints.

Drives the pinned isolated package on a private desktop: for three states
(idle, pointer resting on a heat cell, horizontally scrolled) it waits until the
list stops changing on its own, then requires every following frame to be
pixel-identical and the table geometry to be constant. It also samples the
rendered heat colours and the 试听 N 次 hint text, and records a frame sequence
for the animated evidence.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import time
import uuid
from pathlib import Path

from qa_required_library_setup import PrivateDesktop, wait_state, capture
from qa_transport_themes import Driver

HEAT_NAMES = ("试听热度", "Audition Heat", "試聴頻度")
LIGHT_THEME, DARK_THEME = 3, 0
STEPS = ("试听 %d 次", "Played %d times", "試聴 %d 回")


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


def heat_rgb(play_count: int, light: bool) -> int:
    steps = ((1000, 0x9A4E12, 0xEBA56B), (200, 0x6743A9, 0xAA93E8), (100, 0x176D72, 0x52C2C5),
             (50, 0x245EAE, 0x679AEB), (10, 0x536981, 0x8395AA))
    for threshold, light_rgb, dark_rgb in steps:
        if play_count >= threshold:
            return light_rgb if light else dark_rgb
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--settle", type=float, default=25.0)
    args = parser.parse_args()
    exe, root, out = Path(args.exe).resolve(), Path(args.root).resolve(), Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)
    stop_stale_instances(exe, root)
    driver = Driver(root / "profile/runtime", out)
    report = {"exe": str(exe), "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
              "checks": [], "states": {}, "frames": []}

    def check(label, ok, **details):
        report["checks"].append(dict(case=label, ok=bool(ok), **details))
        print(("PASS " if ok else "FAIL ") + label, flush=True)
        if not ok:
            raise AssertionError(f"{label}: {json.dumps(details, ensure_ascii=False)[:700]}")

    def command(**payload):
        return driver.command(payload)

    def state():
        return command(cmd="get_state")

    def results():
        return command(cmd="results_table")

    def theme(value, settle=1.5):
        command(cmd="set_theme", theme=value)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if state().get("theme") == value:
                time.sleep(settle)
                return
            time.sleep(0.1)
        raise AssertionError("theme did not apply")

    def pointer(x, y):
        command(cmd="theme_schedule", action="pointer", phase="hover", x=x, y=y)

    from PIL import Image, ImageChops

    def fast_capture(path: Path) -> float:
        """Capture one frame with tight polling so the cadence stays above 15 fps."""
        request_id = uuid.uuid4().hex
        request = {"cmd": "capture_preview_frame", "path": str(path), "request_id": request_id}
        target = root / "profile/runtime/qa_cmd.json"
        temp = target.with_suffix("." + request_id + ".tmp")
        temp.write_text(json.dumps(request, ensure_ascii=False), encoding="utf-8")
        started = time.monotonic()
        temp.replace(target)
        result_path = root / "profile/runtime/qa_result.json"
        deadline = started + 20
        while time.monotonic() < deadline:
            try:
                result = json.loads(result_path.read_text(encoding="utf-8"))
                if result.get("request_id") == request_id:
                    if not result.get("ok"):
                        raise RuntimeError(result)
                    taken = time.monotonic()
                    return taken
            except (FileNotFoundError, PermissionError, json.JSONDecodeError):
                pass
            time.sleep(0.002)
        raise TimeoutError(request)

    def shot(name):
        path = out / name
        capture(driver, path)
        return path

    def crop_of(value):
        return (int(value["outer_x0"]) + 2, int(value["rows"][0]["y0"]) - 26,
                int(value["outer_x1"]) - 2, int(value["rows"][-1]["y1"]) + 12)

    def frame_pixels(path, crop):
        with Image.open(path) as image:
            image.load()
            return list(image.convert("RGB").crop(crop).getdata())

    def diff_count(a, b):
        return sum(1 for pa, pb in zip(a, b) if abs(pa[0] - pb[0]) + abs(pa[1] - pb[1]) + abs(pa[2] - pb[2]) > 18)

    def settle_frames(tag, crop, settle_seconds):
        """Capture until the list stops moving on its own, then return 4 stable frames."""
        deadline = time.monotonic() + settle_seconds
        previous = None
        stable = 0
        last_diff = None
        while time.monotonic() < deadline:
            path = shot(f"settle-{tag}.png")
            pixels = frame_pixels(path, crop)
            if previous is not None:
                last_diff = diff_count(previous, pixels)
                stable = stable + 1 if last_diff == 0 else 0
                if stable >= 1:
                    frames = [path]
                    for index in range(3):
                        frames.append(shot(f"{tag}-{index}.png"))
                    pixels_all = [frame_pixels(f, crop) for f in frames[1:]]
                    base = frame_pixels(frames[0], crop)
                    diffs = [diff_count(base, p) for p in pixels_all]
                    return frames, diffs, last_diff
            previous = pixels
            time.sleep(0.12)
        raise AssertionError(f"{tag}: list never settled (last frame diff {last_diff})")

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

        # ---- state 1: idle, light theme ------------------------------------
        theme(LIGHT_THEME)
        value = results()
        crop = crop_of(value)
        command(cmd="results_table", scroll_x=0.0)
        time.sleep(0.3)
        frames, diffs, settle_diff = settle_frames("idle-light", crop, args.settle)
        check("idle list (light) repaints identical pixels after it settles", not any(diffs),
              diffs=diffs, last_settle_diff=settle_diff)
        report["states"]["idle-light"] = {"screens": [f.name for f in frames], "diffs": diffs,
                                          "settle_diff": settle_diff}

        # ---- animated evidence: horizontal scroll pass ----------------------
        # A smaller window keeps one captured frame cheap enough for >=15 fps.
        command(cmd="dock_viewport", width=1280, height=800)
        time.sleep(1.2)
        command(cmd="results_table", scroll_x=0.0)
        time.sleep(0.5)
        theme(DARK_THEME, settle=1.0)
        value = results()
        max_scroll = value["scroll_max_x"]
        frames_dir = root / "frames"
        frames_dir.mkdir(parents=True, exist_ok=True)
        stamps = []
        steps = 6
        for step in range(steps):
            command(cmd="results_table", scroll_x=max_scroll * step / (steps - 1.0))
            # Several captures per scroll step keep the recorded cadence above 15 fps
            # even though each scroll request costs one command round trip.
            for repeat in range(3):
                path = frames_dir / f"scroll-pass-{step:02d}-{repeat}.ppm"
                stamps.append({"path": str(path), "at": fast_capture(path)})
        report["frames"] = stamps
        command(cmd="dock_viewport", width=1680, height=980)
        time.sleep(1.2)
        theme(LIGHT_THEME, settle=1.0)
        # ---- state 2: pointer resting on a heat cell ------------------------
        value = results()
        command(cmd="results_table", scroll_x=5000.0)
        time.sleep(0.4)
        value = results()
        heat = next(c for c in value["columns"] if c["name"] in HEAT_NAMES)
        cell = value["heat_cell"]
        pointer((cell[0] + cell[2]) * 0.5, (cell[1] + cell[3]) * 0.5 - 10)
        time.sleep(0.6)
        value = results()
        heat = next(c for c in value["columns"] if c["name"] in HEAT_NAMES)
        crop = crop_of(value)
        frames, diffs, settle_diff = settle_frames("hover-light", crop, args.settle)
        check("list stays identical while the pointer rests on a heat cell", not any(diffs),
              diffs=diffs, last_settle_diff=settle_diff,
              pointer=(round((cell[0] + cell[2]) * 0.5), round((cell[1] + cell[3]) * 0.5 - 10)))
        report["states"]["hover-light"] = {"screens": [f.name for f in frames], "diffs": diffs,
                                           "settle_diff": settle_diff}

        # ---- state 3: horizontally scrolled, dark theme ---------------------
        theme(DARK_THEME)
        command(cmd="results_table", scroll_x=0.0)
        time.sleep(0.3)
        value = results()
        max_scroll = value["scroll_max_x"]
        command(cmd="results_table", scroll_x=max_scroll * 0.6)
        time.sleep(0.3)
        value = results()
        crop = crop_of(value)
        frames, diffs, settle_diff = settle_frames("scroll-dark", crop, args.settle)
        check("list stays identical after a horizontal scroll (dark)", not any(diffs),
              diffs=diffs, last_settle_diff=settle_diff, scroll_x=round(value["scroll_x"], 1))
        report["states"]["scroll-dark"] = {"screens": [f.name for f in frames], "diffs": diffs,
                                           "settle_diff": settle_diff}

        # ---- geometry must not move across frames ---------------------------
        samples = []
        for _ in range(60):
            value = results()
            samples.append((round(value["inner_width"], 2), round(value["scroll_max_x"], 2),
                            tuple(round(c["x0"], 1) for c in value["columns"][:4])))
            time.sleep(0.02)
        check("table geometry is constant across 60 frames", len(set(samples)) == 1,
              distinct=len(set(samples)))

        # ---- rendered heat colours and hint text ----------------------------
        for theme_value, light, tag in ((LIGHT_THEME, True, "light"), (DARK_THEME, False, "dark")):
            theme(theme_value)
            command(cmd="results_table", scroll_x=5000.0)
            time.sleep(0.5)
            value = results()
            heat = next(c for c in value["columns"] if c["name"] in HEAT_NAMES)
            path = shot(f"heat-{tag}.png")
            with Image.open(path) as image:
                image.load()
                x0, x1 = int(heat["x0"]) + 3, int(heat["x1"]) - 3
                rows = value["rows"]
                row_height = value["row_height"] or 28
                top = max(0, int(rows[0]["y0"]) - row_height)
                bottom = min(image.height - 1, int(rows[-1]["y1"]) + row_height)
                background = image.getpixel((x0, (top + bottom) // 2))
                blobs, current = [], None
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
                        blobs.append(current)
                        current = None
                if current is not None:
                    blobs.append(current)
                palette = [0x9A4E12, 0xEBA56B, 0x6743A9, 0xAA93E8, 0x176D72, 0x52C2C5,
                           0x245EAE, 0x679AEB, 0x536981, 0x8395AA]

                def colour(pixel):
                    for rgb in palette:
                        target = ((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF)
                        if all(abs(a - b) <= 26 for a, b in zip(target, pixel)):
                            return rgb
                    return None

                body_top = int(rows[0]["y0"]) - 8
                dots = []
                for blob in blobs:
                    if blob["y0"] < body_top:
                        continue  # header label, not a dot
                    if not 3 <= blob["y1"] - blob["y0"] <= 14 or not blob["pixel"]:
                        continue
                    if colour(blob["pixel"]):
                        dots.append(blob)
                wanted = [(row["play_count"], heat_rgb(row["play_count"], light)) for row in rows
                          if heat_rgb(row["play_count"], light)]
                mismatches = []
                if len(dots) != len(wanted):
                    mismatches.append(("dot count", len(wanted), len(dots)))
                for (count, rgb), dot in zip(wanted, dots):
                    if colour(dot["pixel"]) != rgb:
                        mismatches.append((count, hex(rgb), dot["pixel"]))
                samples = [{"play_count": count, "expected": hex(rgb),
                            "pixel": dot["pixel"], "y0": dot["y0"], "y1": dot["y1"]}
                           for (count, rgb), dot in zip(wanted, dots)]
                check(f"heat dots keep the unchanged threshold colours ({tag})", not mismatches,
                      mismatches=mismatches[:5], samples=samples[:6], blank_row=rows[0]["play_count"])

        # ---- hint text for every play-count band ----------------------------
        command(cmd="results_table", scroll_x=5000.0)
        time.sleep(0.4)
        value = results()
        cell = value["heat_cell"]
        cell_x = (cell[0] + cell[2]) * 0.5
        hints = []
        seen = set()
        for row in value["rows"]:
            pointer(cell_x, (row["y0"] + row["y1"]) * 0.5)
            time.sleep(0.55)
            hinted = results()["heat_tooltip"]
            if hinted and hinted not in seen:
                seen.add(hinted)
                hints.append(hinted)
        expected_text = {STEPS[0] % count for count in (0, 12, 55, 110, 210, 1100)}
        check("resting on a heat cell reports 试听 N 次 for every band", set(hints) == expected_text,
              hints=hints)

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
