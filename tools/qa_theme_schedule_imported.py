"""Verify imported themes in the day/night selectors through real controls.

The isolation profile must already contain a readable library database; this
script only prepares the theme library and settings inside that profile. It
never attaches to the installed application and never switches the user's
input desktop.
"""
from pathlib import Path
import argparse
import hashlib
import json
import re
import shutil
import time
import traceback

from PIL import Image

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver


LIGHT_THEME = {
    "mainWindowBG": "fff6edf1", "menuBarBG": "fff1e5ea", "menuText": "ff3b2931",
    "frameBgBase": "fffcf9fa", "chromeBorder": "ffb996a7", "popupBG": "fff6edf1",
    "menuPopupBG": "fffcf9fa", "dialogBG": "fff6edf1", "dialogPanelBG": "fffcf9fa",
    "controlAccent": "ffb85c7a", "interfaceText": "ff3b2931",
    "resultsBG": "fffcf9fa", "resultsHeaderBG": "fff1e5ea", "resultsText": "ff3b2931",
    "resultsOutline": "ffb996a7", "resultsSelection": "ffb85c7a",
    "resultsSecondaryText": "ff7c6570", "waveformBG": "fffcf9fa",
    "metadataPanelBG": "fffcf9fa", "metadataPanelText": "ff3b2931",
    "metadataPanelLabel": "ff7c6570", "toolbarBG": "fff6edf1",
    "transportBarBG": "fff1e5ea", "chineseFont": "", "englishFont": "",
}


def write_theme(path, colors):
    path.write_text(json.dumps(colors, ensure_ascii=False), encoding="utf-8")


def prepare_profile(root, manual_theme):
    profile = root / "profile/Local/HarkenSearch"
    settings = profile / "settings.ini"
    assert settings.is_file(), f"prepare an isolation profile with a library first: {settings}"
    text = settings.read_text(encoding="utf-8", errors="replace")
    text = re.sub(r"(?m)^themeScheduleMode=.*$", "themeScheduleMode=0", text)
    text = re.sub(r"(?m)^theme=.*$", f"theme={manual_theme}", text)
    if not re.search(r"(?m)^themeScheduleMode=", text):
        text += "\nthemeScheduleMode=0\n"
    if not re.search(r"(?m)^theme=", text):
        text += f"\ntheme={manual_theme}\n"
    settings.write_text(text, encoding="utf-8")
    for name in ("theme_schedule_day.json", "theme_schedule_night.json"):
        (profile / name).unlink(missing_ok=True)
    themes = profile / "themes"
    shutil.rmtree(themes, ignore_errors=True)
    themes.mkdir(parents=True)
    write_theme(themes / "This-is-a-very-long-imported-theme-name-for-narrow-window.json", LIGHT_THEME)
    write_theme(themes / "HarkenSearch-industrial-gray.json",
                {"mainWindowBG": "ff2d2d2d", "menuBarBG": "ff353535", "menuText": "ffe5e5e5",
                 "frameBgBase": "ff383838", "chromeBorder": "ff555555", "menuPopupBG": "f9383838",
                 "dialogBG": "fa373737", "dialogPanelBG": "ff3a3a3a", "controlAccent": "ff4c8ccc",
                 "interfaceText": "ffe5e5e5"})
    (themes / "broken.json").write_text("{ broken json", encoding="utf-8")
    (themes / "notes.txt").write_text("ignored", encoding="utf-8")
    return profile, themes


def run(args):
    import win32event
    import win32gui
    import win32process

    exe = args.exe.resolve()
    root = args.isolation_root.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    profile, themes = prepare_profile(root, args.manual_theme)
    (root / "profile/runtime").mkdir(parents=True, exist_ok=True)
    driver = Driver(root / "profile/runtime", out)
    desktop = PrivateDesktop()
    report = {"exe": str(exe), "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(), "checks": []}
    process = None
    identity = None
    identity_verified = False

    def cmd(**params):
        return driver.command(params)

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

    def schedule(minute=None):
        if minute is not None:
            cmd(cmd="theme_schedule", action="clock", minute=minute)
            settle()
        return cmd(cmd="theme_schedule", action="state")

    def find(item_id):
        for item in settle()["items"]:
            if item["id"] == item_id:
                a, b, c, d = item["bounds"]
                l, t, r, bot = item["clip"]
                if a >= l - 1 and b >= t - 1 and c <= r + 1 and d <= bot + 1:
                    return item
        raise AssertionError((item_id, state()))

    def click(item_id):
        a, b, c, d = find(item_id)["bounds"]
        for phase in ("hover", "down", "up"):
            cmd(cmd="theme_schedule", action="pointer", phase=phase,
                x=(a + c) / 2, y=(b + d) / 2)
            settle()

    def open_settings():
        if not state()["open"]:
            cmd(cmd="ordinary_button_window", module="settings", action="open")
            settle()
        cmd(cmd="settings_ui", action="resize", width=1120, height=800)
        settle()
        click("nav-1")

    def close_settings():
        if state()["open"]:
            click("done")
            settle()

    def shot(name):
        capture(driver, out / (name + ".png"))
        value = state()
        if value["open"]:
            a, b, c, d = value["bounds"]
            with Image.open(out / (name + ".png")) as image:
                image.crop(tuple(round(v) for v in (a, b, c, d))).save(out / (name + "-settings.png"))

    def check(label, **details):
        report["checks"].append(dict(case=label, **details))
        print(label, flush=True)

    def imported_items():
        items = settle()["items"]
        return sorted([item for item in items if item["id"].startswith("theme-imported-")],
                      key=lambda item: item["bounds"][1])

    def builtin_items():
        items = settle()["items"]
        return sorted([item for item in items if item["id"].startswith("theme-option-")],
                      key=lambda item: item["bounds"][1])

    def start():
        nonlocal process, identity, identity_verified
        identity_verified = False
        process, pid = desktop.start(exe)
        identity = cmd(cmd="magic_eq_identity")
        assert identity["pid"] == pid and Path(identity["exe_path"]).resolve() == exe
        assert Path(identity["isolation_root"]).resolve() == root
        identity_verified = True
        ready = wait_state(driver, lambda v: v["main_ui_ready"] and v["total_count"] > 0,
                           "real library ready", 90)
        report.setdefault("launches", []).append(dict(pid=pid, count=ready["total_count"],
                                                      database=ready["db_path"]))

    def stop():
        nonlocal process
        if process is None:
            return
        if identity_verified:
            cmd(cmd="info_edit_input", action="tray_exit")
            assert win32event.WaitForSingleObject(process, 15000) == 0
            assert win32process.GetExitCodeProcess(process) == 0
        elif win32event.WaitForSingleObject(process, 0) == 0x102:
            win32process.TerminateProcess(process, 1)
            win32event.WaitForSingleObject(process, 15000)
        process.Close()
        process = None

    try:
        start()
        schedule(540)
        open_settings()
        if state()["schedule"] == 0:
            click("automatic")
            click("apply")
            settle()
        assert schedule()["mode"] == 1

        # Day dropdown: five built-ins first, imported themes after them.
        click("day-combo")
        builtins = builtin_items()
        imported = imported_items()
        assert [item["id"] for item in builtins] == [f"theme-option-{i}" for i in range(5)], builtins
        assert [item["id"] for item in imported] == [f"theme-imported-{i}" for i in range(2)], imported
        combo = find("day-combo")["bounds"]
        for item in imported:
            assert item["bounds"][0] >= combo[0] - 1 and item["bounds"][2] <= combo[2] + 1, (item, combo)
        assert [item["bounds"][1] for item in imported] == sorted(item["bounds"][1] for item in imported)
        shot("day-dropdown-light")
        click("theme-imported-1")  # long light theme, sorted after industrial gray
        draft = settle()
        assert draft["draft_day"] == 6 and draft["draft_day_imported"] == "This-is-a-very-long-imported-theme-name-for-narrow-window", draft
        click("apply")
        settle()
        day = schedule(540)
        assert day["day_bg"] == LIGHT_THEME["mainWindowBG"], (day, LIGHT_THEME["mainWindowBG"])
        day_file = profile / "theme_schedule_day.json"
        assert day_file.is_file() and day_file.read_bytes()
        check("day selector lists five built-ins then the imported themes in name order",
              builtinOptions=5, importedOptions=2)
        check("choosing an imported light theme stores the day snapshot and the label shows its name",
              draftDay=draft["draft_day"], dayBackground=day["day_bg"])

        close_settings()
        open_settings()
        reopened = settle()
        assert reopened["draft_day"] == 6 and reopened["draft_day_imported"] == "This-is-a-very-long-imported-theme-name-for-narrow-window", reopened
        shot("day-reopened-light")

        # Night dropdown in the dark schedule period.
        close_settings()
        schedule(1080)
        open_settings()
        click("night-combo")
        imported = imported_items()
        assert [item["id"] for item in imported] == [f"theme-imported-{i}" for i in range(2)], imported
        shot("night-dropdown-dark")
        click("theme-imported-0")  # HarkenSearch-industrial-gray
        draft = settle()
        assert draft["draft_night"] == 5 and draft["draft_night_imported"] == "HarkenSearch-industrial-gray", draft
        click("apply")
        settle()
        night = schedule(1080)
        assert night["night_bg"] == "ff2d2d2d", night
        night_file = profile / "theme_schedule_night.json"
        assert night_file.is_file() and night_file.read_bytes()
        day_bytes = day_file.read_bytes()
        check("night selector accepts an imported theme without changing the day snapshot",
              draftNight=draft["draft_night"], nightBackground=night["night_bg"],
              dayFileUnchanged=day_file.read_bytes() == day_bytes)
        close_settings()

        # Real process restart keeps both labels and snapshots.
        stop()
        start()
        open_settings()
        restarted = settle()
        assert restarted["draft_day"] == 6 and restarted["draft_day_imported"] == "This-is-a-very-long-imported-theme-name-for-narrow-window", restarted
        assert restarted["draft_night"] == 5 and restarted["draft_night_imported"] == "HarkenSearch-industrial-gray", restarted
        assert day_file.read_bytes() == day_bytes
        shot("restart-both")
        check("process restart keeps both imported labels and both saved snapshots")
        close_settings()

        # Removing the theme file drops it from the list but keeps the snapshot usable.
        night_bytes = night_file.read_bytes()
        (themes / "HarkenSearch-industrial-gray.json").unlink()
        open_settings()
        click("night-combo")
        imported = imported_items()
        assert len(imported) == 1, imported
        shot("night-after-delete")
        after_delete = settle()
        assert after_delete["draft_night"] == -1 and after_delete["draft_night_imported"] == "", after_delete
        assert night_file.read_bytes() == night_bytes
        assert not schedule()["night_warning"], schedule()["night_warning"]
        click("done")
        check("deleting the theme file removes it from the list; the saved palette still loads as Custom",
              importedOptionsAfterDelete=len(imported), draftNight=after_delete["draft_night"])

        # Narrow window: long names stay inside the control width.
        cmd(cmd="settings_ui", action="resize", width=880, height=800)
        settle()
        click("day-combo")
        combo = find("day-combo")["bounds"]
        imported = imported_items()
        assert imported, imported
        for item in imported:
            assert item["bounds"][0] >= combo[0] - 1 and item["bounds"][2] <= combo[2] + 1, (item, combo)
            l, t, r, b = item["clip"]
            assert item["bounds"][2] <= r + 1 and item["bounds"][3] <= b + 1, item
        shot("narrow-long-name")
        check("narrow window keeps every imported row inside the selector width",
              selectorWidth=combo[2] - combo[0], visibleOptions=len(imported), longestVisibleWidth=max(i["bounds"][2] - i["bounds"][0] for i in imported))

        # Empty library: no imported group and no empty separator.
        for down in (True, False):
            cmd(cmd="settings_ui", action="key", key="Escape", down=down)
            settle()
        close_settings()
        for path in themes.glob("*.json"):
            path.unlink()
        open_settings()
        click("day-combo")
        assert not imported_items()
        assert [item["id"] for item in builtin_items()] == [f"theme-option-{i}" for i in range(5)]
        shot("empty-imported-group")
        for down in (True, False):
            cmd(cmd="settings_ui", action="key", key="Escape", down=down)
            settle()
        click("done")
        empty = schedule(540)
        assert empty["day_bg"] == LIGHT_THEME["mainWindowBG"] and not empty["day_warning"]
        check("empty imported library keeps the five built-ins and the saved snapshot",
              importedOptions=0, dayBackground=empty["day_bg"])
        schedule(-1)
        report["passed"] = True
    except Exception:
        report["error"] = traceback.format_exc()
        print(report["error"], flush=True)
        try:
            if identity_verified:
                shot("failure")
        except Exception:
            pass
        raise
    finally:
        if process is not None:
            try:
                stop()
            except Exception:
                if win32event.WaitForSingleObject(process, 0) == 0x102:
                    win32process.TerminateProcess(process, 1)
                report["forcedTermination"] = True
        desktop.close()
        (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--manual-theme", type=int, default=0)
    run(parser.parse_args())
