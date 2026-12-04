"""Verify the Simplified Chinese label of the personal export-suffix option.

Runs the isolated preview EXE on a private desktop and checks the actual drawn
settings row in both languages, plus the unchanged persisted switch behaviour.
HARKEN-20261125-EXPORT-SUFFIX-ZH.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import time
import traceback
from pathlib import Path

from PIL import Image

from qa_fresh_result_driver import FreshResultDriver as Driver
from qa_required_library_setup import PrivateDesktop, capture, wait_state

ZH_LABEL = "导出时保留处理后缀"
EN_LABEL = "Harken Search output: keep processing suffixes"


def run(args: argparse.Namespace) -> None:
    import win32con
    import win32event
    import win32gui
    import win32process

    exe = args.exe.resolve()
    root = args.isolation_root.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    (root / "profile/runtime").mkdir(parents=True, exist_ok=True)
    runtime = root / "profile/runtime"
    driver = Driver(runtime, out)
    desktop = PrivateDesktop()
    profile = root / "profile/Local/HarkenSearch/settings.ini"
    report = dict(exe=str(exe), sha256=hashlib.sha256(exe.read_bytes()).hexdigest(), checks=[])
    process = None
    identity = None
    verified = False

    def cmd(**payload):
        return driver.command(payload)

    def state():
        return cmd(cmd="settings_ui")

    def settle():
        first = state()["frame"]
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            value = state()
            if value["frame"] > first + 2:
                return value
            time.sleep(0.04)
        raise AssertionError("No fresh settings frame")

    def item(item_id):
        value = next(i for i in settle()["items"] if i["id"] == item_id)
        a, b, c, d = value["bounds"]
        l, t, r, bot = value["clip"]
        assert a >= l - 1 and b >= t - 1 and c <= r + 1 and d <= bot + 1, value
        return value

    def pointer(x, y):
        ox, oy = win32gui.ClientToScreen(identity["hwnd"], (0, 0))
        for phase in ("hover", "down", "up"):
            cmd(cmd="theme_schedule", action="pointer", phase=phase, x=x - ox, y=y - oy)
            settle()

    def click(item_id):
        a, b, c, d = item(item_id)["bounds"]
        pointer((a + c) / 2, (b + d) / 2)

    def key(name):
        for down in (True, False):
            cmd(cmd="settings_ui", action="key", key=name, down=down)
            settle()

    def query(value):
        click("search")
        cmd(cmd="settings_ui", action="key", key="Ctrl", down=True)
        settle()
        key("A")
        cmd(cmd="settings_ui", action="key", key="Ctrl", down=False)
        settle()
        cmd(cmd="info_edit_input", action="text", text=value)
        settle()

    def open_settings():
        if not state()["open"]:
            cmd(cmd="ordinary_button_window", module="settings", action="open")
            settle()
        cmd(cmd="settings_ui", action="resize", width=1120, height=800)
        settle()

    def focus_language():
        query("language")
        click("result-language")
        settle()
        item("language")

    def choose(index):
        click("language")
        settle()
        for i in range(3):
            item("option-" + str(i))
        click("option-" + str(index))
        settle()

    def shot(name):
        capture(driver, out / (name + ".png"))
        value = state()
        if value["open"]:
            a, b, c, d = value["bounds"]
            ox, oy = win32gui.ClientToScreen(identity["hwnd"], (0, 0))
            with Image.open(out / (name + ".png")) as image:
                image.crop(tuple(round(x) for x in (a - ox, b - oy, c - ox, d - oy))).save(
                    out / (name + "-settings.png")
                )

    def label_shot(source, name, row):
        """3x crop of the whole settings row so the drawn label stays readable."""
        left, top, right, bottom = row["bounds"]
        sx, _, _, _ = state()["bounds"]
        ox, oy = win32gui.ClientToScreen(identity["hwnd"], (0, 0))
        box = (round(sx + 16 - ox), round(top - 12 - oy), round(right + 12 - ox), round(bottom + 12 - oy))
        with Image.open(out / (source + ".png")) as image:
            crop = image.crop(box)
            crop.resize((crop.width * 3, crop.height * 3), Image.NEAREST).save(out / (name + ".png"))

    def saved(setting):
        if not profile.is_file():
            return None
        for line in profile.read_text("utf-8-sig").splitlines():
            if line.startswith(setting + "="):
                return line.split("=", 1)[1]
        return None

    def rendered_label():
        text = next((t for t in settle()["rendered_texts"] if t["id"] == "label-suffix"), None)
        assert text, "settings row label was not observed"
        a, b, c, d = text["bounds"]
        l, t, r, bot = text["clip"]
        assert a >= l - 1 and b >= t - 1 and c <= r + 1 and d <= bot + 1, text
        return text["text"]

    def check(label, **details):
        report["checks"].append(dict(case=label, **details))
        print(label, flush=True)

    def start():
        nonlocal process, identity, verified
        verified = False
        process, pid = desktop.start(
            exe, environment_overrides={"AURA_RUNTIME_ROOT": str(runtime)}
        )
        identity = cmd(cmd="magic_eq_identity")
        assert identity["pid"] == pid
        assert Path(identity["exe_path"]).resolve() == exe
        assert Path(identity["isolation_root"]).resolve() == root
        verified = True
        ready = wait_state(driver, lambda v: v["main_ui_ready"], "main UI ready", 90)
        report.setdefault("launches", []).append(
            dict(pid=pid, count=ready["total_count"], database=ready["db_path"])
        )
        return ready

    def stop():
        nonlocal process
        if process is None:
            return
        if verified:
            cmd(cmd="info_edit_input", action="tray_exit")
            assert win32event.WaitForSingleObject(process, 15000) == win32con.WAIT_OBJECT_0
            assert win32process.GetExitCodeProcess(process) == 0
        elif win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
            win32process.TerminateProcess(process, 1)
        process.Close()
        process = None

    def ensure_library():
        current = cmd(cmd="get_state")
        if not current["new_db_dialog_open"]:
            return
        cmd(cmd="info_edit_input", action="new_db_name", text="ExportSuffixQA")
        settle()
        cmd(cmd="info_edit_input", action="new_db_create")
        wait_state(
            driver,
            lambda s: bool(s["db_path"]) and not s["db_switch_in_progress"] and not s["new_db_dialog_open"],
            "isolated library ready",
        )

    try:
        start()
        ensure_library()
        open_settings()
        if state()["live_language"] != 0:
            click("nav-1")
            focus_language()
            choose(0)
            click("apply")
            settle()
        assert state()["rendered_language"] == 0
        click("nav-7")
        settle()
        row = item("suffix")
        assert rendered_label() == ZH_LABEL, rendered_label()
        shot("01-zh-personal")
        label_shot("01-zh-personal", "01-zh-row-3x", row)
        check(
            "Simplified Chinese draws the localized export-suffix label",
            rendered=rendered_label(),
            row=row,
        )

        original = saved("keepHarkenSearchOutputProcessingSuffix")
        assert original in ("0", "1"), original
        click("suffix")
        assert settle()["pending"]
        click("apply")
        settle()
        toggled = saved("keepHarkenSearchOutputProcessingSuffix")
        assert toggled == ("0" if original == "1" else "1"), (original, toggled)
        click("suffix")
        click("apply")
        settle()
        assert saved("keepHarkenSearchOutputProcessingSuffix") == original
        check(
            "The same row still toggles and persists the export-suffix switch",
            before=original,
            toggled=toggled,
            restored=saved("keepHarkenSearchOutputProcessingSuffix"),
        )

        if args.gif:
            frames = []

            def grab(count):
                for _ in range(count):
                    path = out / ("gif-%03d.png" % len(frames))
                    capture(driver, path)
                    frames.append(path)
                    time.sleep(0.02)

            grab(6)
            click("suffix")
            grab(9)
            click("apply")
            grab(5)
            click("suffix")
            grab(9)
            click("apply")
            grab(5)
            assert saved("keepHarkenSearchOutputProcessingSuffix") == original
            a, b, c, d = state()["bounds"]
            ox, oy = win32gui.ClientToScreen(identity["hwnd"], (0, 0))
            box = (round(a - ox), round(b - oy), round(c - ox), round(d - oy))
            images = []
            for path in frames:
                with Image.open(path) as image:
                    crop = image.crop(box)
                    height = 520
                    width = round(crop.width * height / crop.height)
                    images.append(crop.resize((width, height), Image.LANCZOS).convert("RGB"))
            images[0].save(
                out / "toggle.gif",
                save_all=True,
                append_images=images[1:],
                duration=90,
                loop=0,
                optimize=True,
            )
            report["gif"] = str(out / "toggle.gif")
            check("Toggle states recorded as a looped GIF", frames=len(images))

        click("nav-1")
        focus_language()
        choose(1)
        click("apply")
        settle()
        assert state()["rendered_language"] == 1
        click("nav-7")
        settle()
        row = item("suffix")
        assert rendered_label() == EN_LABEL, rendered_label()
        shot("02-en-personal")
        label_shot("02-en-personal", "02-en-row-3x", row)
        check(
            "English keeps the original export-suffix label",
            rendered=rendered_label(),
            row=row,
        )

        click("nav-1")
        focus_language()
        choose(0)
        click("apply")
        settle()
        assert state()["rendered_language"] == 0
        click("nav-7")
        settle()
        assert rendered_label() == ZH_LABEL
        shot("03-zh-restored")
        check("Chinese label survives switching back from English", rendered=rendered_label())
        report["passed"] = True
    except Exception:
        report["error"] = traceback.format_exc()
        print(report["error"], flush=True)
        try:
            if verified:
                shot("failure")
        except Exception:
            pass
        raise
    finally:
        if process is not None:
            try:
                stop()
            except Exception:
                if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
                    win32process.TerminateProcess(process, 1)
                report["forcedTermination"] = True
        desktop.close()
        (out / "report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8"
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--gif", action="store_true")
    run(parser.parse_args())
