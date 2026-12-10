from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
import math
from pathlib import Path
import subprocess
import time
import traceback
from zipfile import ZipFile

from PIL import Image
from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver


@contextmanager
def deny_destination_writes(destination):
    import win32api
    import win32con
    import win32security

    info = win32security.DACL_SECURITY_INFORMATION
    descriptor = win32security.GetFileSecurity(str(destination), info)
    token = win32security.OpenProcessToken(win32api.GetCurrentProcess(), win32con.TOKEN_QUERY)
    try:
        sid, _ = win32security.GetTokenInformation(token, win32security.TokenUser)
        account = win32security.ConvertSidToStringSid(sid)
    finally:
        token.Close()
    try:
        subprocess.run(["icacls", str(destination), "/deny", f"*{account}:(WD,AD)"],
                       capture_output=True, check=True)
        try:
            with (destination / "deny-probe.tmp").open("xb"):
                pass
        except PermissionError:
            yield
        else:
            (destination / "deny-probe.tmp").unlink()
            raise AssertionError("The test did not deny creating a file")
    finally:
        win32security.SetFileSecurity(str(destination), info, descriptor)


def run(args):
    import win32con
    import win32event
    import win32gui
    import win32process

    root, exe, out = args.root.resolve(), args.exe.resolve(), args.output.resolve()
    assert exe.is_relative_to(root) and exe.parent == root / "candidate", (exe, root)
    out.mkdir(parents=True, exist_ok=False)
    runtime = root / "profile/runtime"
    fixture_dir = (root / "updates").resolve()
    export_dir = (root / "profile/Local/HarkenSearch/diagnostic-exports").resolve()
    assert fixture_dir.parent == root and export_dir.is_relative_to(root), (fixture_dir, export_dir)
    fixture_dir.mkdir(exist_ok=True)
    export_dir.mkdir(parents=True, exist_ok=True)
    source = fixture_dir / "patch-info.json"
    fixture = json.dumps({
        "schema_version": 1, "product": "aris", "channel": "stable",
        "snapshot": {"schema_version": 1, "phase": "error", "candidate": None,
                     "ready_patch": None, "downloaded_bytes": 0,
                     "last_error": "private-test-token C:/private-library",
                     "restart_confirmed": False},
        "failure_count": 3, "apply_attempts": 1,
        "rollback": {"pending": False, "version": "", "reason": ""},
        "staged_relative_path": "", "diagnostic_relative_path": "logs/private-name.txt",
    }).encode("utf-8")
    assert not source.exists() or source.read_bytes() == fixture, "Do not overwrite an existing updater record"
    report = {"exe": str(exe), "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
              "isolation_root": str(root), "update_fixture": str(source), "checks": []}
    process = None
    identity = None
    driver = Driver(runtime, out)
    desktop = PrivateDesktop()

    def cmd(**payload):
        return driver.command(payload)

    def settle():
        first = cmd(cmd="settings_ui")["frame"]
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            state = cmd(cmd="settings_ui")
            if state["frame"] > first + 2:
                assert not state.get("imgui_errors"), state.get("imgui_log")
                return state
        raise AssertionError("No fresh settings frame")

    def item(state, name):
        visible = []
        for entry in state["items"]:
            if entry["id"] != name:
                continue
            left, top, right, bottom = entry["bounds"]
            clip_l, clip_t, clip_r, clip_b = entry["clip"]
            if clip_l - 1 <= left < right <= clip_r + 1 and clip_t - 1 <= top < bottom <= clip_b + 1:
                visible.append(entry)
        assert len(visible) == 1, (name, state["page"], state["items"])
        return visible[0]["bounds"]

    def click(name):
        left, top, right, bottom = item(settle(), name)
        for phase in ("hover", "down", "up"):
            receipt = cmd(cmd="theme_schedule", action="pointer", phase=phase,
                          x=(left + right) / 2, y=(top + bottom) / 2)
            assert receipt["ok"], (name, phase, receipt)
            settle()

    def scroll_to(name, window):
        cmd(cmd="settings_ui", action="scroll", window=window, y=0)
        state = settle()
        row = next(entry for entry in state["items"] if entry["id"] == name)
        if row["bounds"][3] > row["clip"][3]:
            cmd(cmd="settings_ui", action="scroll", window=window,
                y=math.ceil(row["bounds"][1] - row["clip"][1]))
            settle()

    def open_settings(theme):
        cmd(cmd="set_theme", theme=theme)
        if not settle()["open"]:
            cmd(cmd="ordinary_button_window", module="settings", action="open")
            settle()
        cmd(cmd="settings_ui", action="resize", width=1120, height=800)
        settle()
        scroll_to("nav-9", "SettingsNavigation")
        click("nav-9")
        assert settle()["page"] == 9

    def set_option(name, index):
        cmd(cmd="settings_ui", action="resize", width=1120, height=800)
        settle()
        scroll_to("nav-1", "SettingsNavigation")
        click("nav-1")
        scroll_to(name, "SettingsBody")
        click(name)
        click(f"option-{index}")
        if settle()["pending"]:
            click("apply")
        assert not settle()["pending"], name

    def screenshot(label):
        state = settle()
        raw = out / (label + "-full.png")
        capture(driver, raw)
        origin_x, origin_y = win32gui.ClientToScreen(identity["hwnd"], (0, 0))
        left, top, right, bottom = state["bounds"]
        bounds = tuple(round(value) for value in (left-origin_x, top-origin_y, right-origin_x, bottom-origin_y))
        target = out / (label + ".png")
        with Image.open(raw) as image:
            image.crop(bounds).save(target)
        return str(target)

    def read_status():
        state = settle()
        seen = [text["text"] for text in state["rendered_texts"] if text["id"] == "diagnostic-export-message"]
        return seen[0] if seen else "", state

    def export(label, expected_message, expected_inputs, source_expected):
        before = {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in export_dir.glob("*.zip")}
        click("diagnosticExport")
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            message, observed = read_status()
            if expected_message in message:
                break
        else:
            raise AssertionError((label, expected_message, message))
        for name in ("diagnosticExport", "diagnostic-export-status", "diagnostic-export-path"):
            item(observed, name)
        after = {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                 for path in export_dir.glob("*.zip")}
        assert all(after.get(name) == sha for name, sha in before.items()), "An earlier ZIP changed"
        assert not list(export_dir.glob("*.tmp")), "A staging file leaked"
        added = set(after) - set(before)
        if expected_inputs:
            assert len(added) == 1, (label, before, after)
            archive_path = export_dir / added.pop()
            item(observed, "diagnostic-export-reveal")
            with ZipFile(archive_path) as archive:
                assert archive.testzip() is None
                names = {"manifest.json"}
                for key, filename in (("diagnostics", "diagnostics.json"), ("update_state", "update-state.json")):
                    if expected_inputs[key] == "included":
                        names.add(filename)
                assert set(archive.namelist()) == names, archive.namelist()
                manifest = json.loads(archive.read("manifest.json"))
                assert manifest["inputs"] == expected_inputs, manifest
                for name in names:
                    assert b"private-" not in archive.read(name), name
                if "update-state.json" in names:
                    update = json.loads(archive.read("update-state.json"))
                    assert update["snapshot"]["phase"] == "error" and update["failure_count"] == 3, update
                if "diagnostics.json" in names:
                    assert len(json.loads(archive.read("diagnostics.json"))) > 0
            (out / archive_path.name).write_bytes(archive_path.read_bytes())
        else:
            assert not added and not any(entry["id"] == "diagnostic-export-reveal" for entry in observed["items"])
            archive_path = None
        assert (source.read_bytes() if source.exists() else None) == source_expected
        report["checks"].append({"case": label, "message": message, "inputs": expected_inputs,
                                 "screenshot": screenshot(label),
                                 "archive": str(archive_path) if archive_path else None})
        print(label, flush=True)

    def start():
        nonlocal process, identity
        process, pid = desktop.start(exe)
        identity = driver.command({"cmd": "magic_eq_identity"}, timeout=60)
        assert identity["pid"] == pid and Path(identity["exe_path"]).resolve() == exe, identity
        assert Path(identity["isolation_root"]).resolve() == root, identity
        state = wait_state(driver, lambda value: value["main_ui_ready"], "preview startup", 70)
        if not state["db_path"]:
            wait_state(driver, lambda value: value["new_db_dialog_open"], "isolated empty library setup")
            cmd(cmd="info_edit_input", action="new_db_name", text="DiagnosticExportQA")
            time.sleep(.2)
            cmd(cmd="info_edit_input", action="new_db_create")
        state = wait_state(driver, lambda value: bool(value["db_path"]) and not value["db_switch_in_progress"]
                           and not value["new_db_dialog_open"], "isolated empty library")
        assert Path(state["db_path"]).resolve().is_relative_to(root) and state["total_count"] == 0, state["db_path"]

    def stop():
        nonlocal process
        if process is None:
            return
        try:
            if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
                cmd(cmd="info_edit_input", action="exit")
                assert win32event.WaitForSingleObject(process, 15000) == win32con.WAIT_OBJECT_0
            assert win32process.GetExitCodeProcess(process) == 0, "Preview exited abnormally"
        finally:
            if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
                win32process.TerminateProcess(process, 1)
            process.Close()
            process = None

    def layout_matrix():
        if source.exists():
            assert source.read_bytes() == fixture
            source.unlink()
        report["layout_checks"] = []
        open_settings(0)
        for scale, option in ((100, 2), (125, 3), (150, 4), (200, 6)):
            set_option("uiScale", option)
            settings = (export_dir.parent / "settings.ini").read_text(encoding="utf-8-sig").splitlines()
            assert f"uiScalePercent={scale}" in settings, (scale, option)
            for index, lang, message in (
                (0, "zh", "缺少更新状态（未找到）"),
                (1, "en", "Missing: update state (not found)"),
                (2, "ja", "更新状態なし（未検出）"),
            ):
                set_option("language", index)
                assert settle()["rendered_language"] == index
                open_settings(0)
                for width, height in ((1120, 800), (880, 600)):
                    cmd(cmd="settings_ui", action="resize", width=width, height=height)
                    observed = settle()
                    width_found = observed["bounds"][2] - observed["bounds"][0]
                    height_found = observed["bounds"][3] - observed["bounds"][1]
                    assert abs(width_found-width) <= 1 and abs(height_found-height) <= 1, observed["bounds"]
                    cmd(cmd="settings_ui", action="scroll", y=0)
                    label = f"layout-{scale}-{lang}-{width}x{height}"
                    export(label, message, {"diagnostics": "disabled", "update_state": "missing"}, None)
                    report["layout_checks"].append(label)
        set_option("uiScale", 2)
        set_option("language", 0)
        for theme in (1, 2, 3):
            open_settings(theme)
            screenshot(f"theme-{theme}")

    def record_export():
        open_settings(0)
        source.write_bytes(fixture)
        state = settle()
        left, top, right, bottom = item(state, "diagnosticExport")
        origin_x, origin_y = win32gui.ClientToScreen(identity["hwnd"], (0, 0))
        window_left, window_top, _, _ = state["bounds"]
        crop = tuple(round(value) for value in (
            window_left-origin_x+228, window_top-origin_y+96,
            window_left-origin_x+1104, window_top-origin_y+282))
        raw = runtime / "diagnostic-export-record.ppm"
        assert not raw.exists()
        before = set(export_dir.glob("*.zip"))
        frames, times = [], []
        start_time = time.monotonic()
        try:
            for index in range(64):
                phase = {12: "hover", 17: "down", 21: "up"}.get(index)
                if phase:
                    receipt = driver.command({"cmd": "theme_schedule", "action": "pointer",
                        "phase": phase, "x": (left+right)/2, "y": (top+bottom)/2}, poll=.004)
                    assert receipt["ok"], receipt
                driver.command({"cmd": "capture_preview_frame", "path": str(raw)}, poll=.004)
                deadline = time.monotonic() + 2
                while True:
                    try:
                        with Image.open(raw) as frame:
                            frames.append(frame.crop(crop).convert("RGB"))
                        raw.unlink()
                        break
                    except OSError:
                        if time.monotonic() >= deadline:
                            raise
                        time.sleep(.004)
                times.append(time.monotonic())
                time.sleep(max(0., start_time+(index+1)/15-time.monotonic()))
            message, _ = read_status()
            assert "已导出" in message and len(set(export_dir.glob("*.zip")) - before) == 1
            assert source.read_bytes() == fixture
            intervals = [round((end-begin)*1000) for begin, end in zip(times, times[1:])]
            intervals.append(round(1000/15))
            path = out / "export-real-click.gif"
            frames[0].save(path, save_all=True, append_images=frames[1:],
                           duration=intervals, loop=0, optimize=True)
            report["recording"] = {"file": str(path), "frames_captured": len(frames),
                                   "seconds": (times[-1]-times[0]),
                                   "capture_fps": (len(frames)-1)/(times[-1]-times[0])}
            print(json.dumps(report["recording"]), flush=True)
        finally:
            if raw.is_file():
                raw.unlink()

    try:
        start()
        if args.layout_matrix or args.record_export:
            record_export() if args.record_export else layout_matrix()
            stop()
            report["passed"] = True
            return
        open_settings(0)
        report["idle"] = screenshot("idle-dark")
        source.write_bytes(fixture)
        export("logs-disabled-dark", "缺少诊断日志（未开启）",
               {"diagnostics": "disabled", "update_state": "included"}, fixture)
        click("logging")
        click("apply")
        time.sleep(.6)
        export("success-dark", "已导出", {"diagnostics": "included", "update_state": "included"}, fixture)
        source.unlink()
        export("state-missing-dark", "缺少更新状态（未找到）",
               {"diagnostics": "included", "update_state": "missing"}, None)
        open_settings(10)
        export("state-missing-light", "缺少更新状态（未找到）",
               {"diagnostics": "included", "update_state": "missing"}, None)
        source.write_bytes(fixture)
        with deny_destination_writes(export_dir):
            export("access-denied-light", "没有写入权限", None, fixture)
        open_settings(0)
        with deny_destination_writes(export_dir):
            export("access-denied-dark", "没有写入权限", None, fixture)
        open_settings(10)
        export("success-light", "已导出", {"diagnostics": "included", "update_state": "included"}, fixture)
        click("logging")
        click("apply")
        export("logs-disabled-light", "缺少诊断日志（未开启）",
               {"diagnostics": "disabled", "update_state": "included"}, fixture)
        stop()
        start()
        open_settings(0)
        export("restart-and-repeat", "缺少诊断日志（未开启）",
               {"diagnostics": "disabled", "update_state": "included"}, fixture)
        stop()
        report["passed"] = True
    except Exception:
        report["error"] = traceback.format_exc()
        print(report["error"], flush=True)
        raise
    finally:
        try:
            stop()
        finally:
            desktop.close()
            (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--layout-matrix", action="store_true")
    mode.add_argument("--record-export", action="store_true")
    run(parser.parse_args())
