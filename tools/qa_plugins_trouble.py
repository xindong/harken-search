"""What Harken does when a plugin misbehaves, and where a file from a plugin can be dropped.

Runs in an isolated native build with the test library PluginProbe, whose "mode" setting decides
what it does. The mode is picked in the plugin's settings, the way a user changes any other one.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import sys
import time
import wave
from pathlib import Path

import win32con
import win32gui

from qa_owned_theme_dialog import start_file_dialog_worker
from qa_plugins import LIBRARY, PLAYER, PLAYLIST, OtherProgram, Session

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "sdk/tools"))
import pack_plugin  # noqa: E402

NAME = "test.probe"
MODES = ["ok", "draw-crash", "draw-throw", "ask", "drag", "thread-crash"]


def package(library: Path, folder: Path, version="1.0.0", **changes) -> Path:
    manifest = {"schema": 1, "id": NAME, "version": version, "name": {"zh": "坏脾气", "en": "Grumpy"}, "author": "Test",
                "api": "1.0", "minHarken": "1.0.0", "platforms": {"win-x64": "win-x64/Probe.dll"}, "uses": ["export", "library"],
                "panel": {"dock": "bottom", "width": 260, "height": 160, "minWidth": 200, "minHeight": 110},
                "settings": [{"key": "mode", "type": "choice", "label": {"zh": "模式", "en": "Mode"}, "default": "ok",
                              "options": [{"value": mode, "label": mode} for mode in MODES]}], **changes}
    path = folder / f"Probe-{version}-{hashlib.sha256(json.dumps(changes).encode()).hexdigest()[:6]}.harkenplugin"
    pack_plugin.write(path, {"plugin.json": json.dumps(manifest, ensure_ascii=False).encode(), "win-x64/Probe.dll": library.read_bytes(),
                             "locale/zh.json": b'{"hello":"hello"}', "locale/en.json": b'{"hello":"hello"}'})
    return path


def run(options) -> int:
    root, out = options.isolation_root.resolve(), options.output.resolve()
    for folder in ("plugins", "profile"):
        shutil.rmtree(root / folder, ignore_errors=True)
    session = Session(options.exe.resolve(), root, out)
    packages = root / "packages"
    shutil.rmtree(packages, ignore_errors=True)
    packages.mkdir(parents=True)

    def install(path, accept="安装"):
        session.command(cmd="plugins", open=str(path))
        offer = session.until(lambda: session.plugins()["offer"], "the package is looked at")
        session.settle(4)
        if accept:
            session.button(accept)
        return offer

    def update_center():
        return session.command(cmd="update_notice", action="state")["visible"]

    def whole(label):
        """The button's text is inside the button, and the button inside what is shown."""
        found = session.until(lambda: next((b for b in reversed(session.buttons()) if b["label"] == label), None), f"button {label}")
        (left, top, right, bottom), (width, height), clip = found["bounds"], found["text_size"], found["clip"]
        session.check(right - left >= width and bottom - top >= height and left >= clip[0] and top >= clip[1]
                      and right <= clip[2] and bottom <= clip[3], f"{label} is drawn whole", found)

    def choose(mode):
        session.unfold()
        session.click("plugin-mode")
        session.settle(3)
        session.click("option-" + mode)
        session.click("apply")
        session.settle(3)
        return session.plugins()["values"].get(f"plugin.{NAME}.mode")

    try:
        session.remember(diagnosticMode=1)
        session.start()
        # Too new for this Harken.
        offer = install(package(options.probe, packages, minHarken="99.0.0"), None)
        session.shot("01-needs-harken")
        session.check(offer["problem"] == 3, "a plugin for a newer Harken is refused", offer)
        whole("更新 Harken")
        session.button("关闭")
        session.check(not session.plugins()["offer"] and not update_center(), "closing only closes")
        install(package(options.probe, packages, minHarken="99.0.0"), "更新 Harken")
        session.until(update_center, "the refusal leads to the update center")
        session.settle(6)
        session.shot("01b-update-center")
        session.check(not session.plugins()["offer"] and not session.plugins()["plugins"], "nothing was installed")
        session.command(cmd="update_notice", action="close")

        install(package(options.probe, packages))
        session.until(lambda: (session.plugin(NAME) or {}).get("running"), "installed")
        session.open_settings()
        session.click("plugin-next")
        session.until(lambda: session.panel(NAME).get("rect"), "the panel is drawn")
        session.settle(6)
        place = session.panel(NAME)["rect"]
        for state in (win32con.SW_MINIMIZE, win32con.SW_RESTORE):
            win32gui.ShowWindow(session.identity["hwnd"], state)
            time.sleep(0.5)
        session.command(cmd="dock_viewport", width=1500, height=950)
        session.settle(30)
        panel = session.panel(NAME)
        session.check(not panel["floating"] and panel["rect"] == place, "minimised and back, the panel is where it was", (place, panel))

        # The same from within Settings, where unsaved settings are asked about first.
        session.unfold()
        session.click("plugin-mode")
        session.settle(3)
        session.click("option-ask")
        session.check(session.edits(), "there is an unsaved setting")
        install(package(options.probe, packages, minHarken="99.0.0"), None)
        session.shot("01c-needs-harken-in-settings")
        session.button("更新 Harken")
        session.until(lambda: session.item("keep-editing"), "asks about the unsaved setting")
        session.click("keep-editing")
        session.settle(4)
        session.check(session.settings()["open"] and session.edits() and not update_center(), "keeping on editing loses nothing")
        install(package(options.probe, packages, minHarken="99.0.0"), "更新 Harken")
        session.until(lambda: session.item("discard"), "asks again")
        session.click("discard")
        session.until(lambda: update_center() and not session.settings()["open"], "Settings give way to the update center")
        session.check(session.values_of(NAME).get("mode", "ok") == "ok", "the discarded setting was not applied")
        session.command(cmd="update_notice", action="close")

        for mode in ("draw-crash", "draw-throw"):
            session.check(choose(mode) == mode, f"the setting is applied: {mode}")
            session.until(lambda: not session.plugin(NAME)["running"], "stopped after the crash")
            session.check(session.plugin(NAME)["problem"] == 7 and not session.panel(NAME)["visible"], f"{mode}: the plugin stops, its panel goes away")
            session.open_settings()
            session.settle(4)
            session.shot(f"02-{mode}")
            session.check(session.plugin(NAME)["status"] == "上次运行出错，已停用", "the card says why")
            # Harken itself goes on: it still answers, searches and lists.
            session.command(cmd="search", query="nothing")
            session.settle(3)
            session.command(cmd="search", query="")
            session.check(session.running(), "Harken keeps working")
            session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "ok"})
            session.click("plugin-next")  # 重新启用
            session.until(lambda: session.plugin(NAME)["running"], "switched on again")
            session.check(session.panel(NAME)["visible"], "switching on again brings the panel back")

        # Something unsaved: switching off, updating and closing all ask first.
        session.check(choose("ask") == "ask", "the setting is applied: ask")
        session.open_settings()
        session.click("plugin-switch")
        session.until(lambda: session.plugin(NAME)["stopping"], "asks before switching off")
        session.settle(4)
        session.shot("03-ask-off")
        session.button("Cancel")
        session.until(lambda: not session.plugin(NAME)["stopping"], "cancelled")
        session.check(session.plugin(NAME)["running"] and session.plugin(NAME)["enabled"], "cancelling keeps the plugin on")
        install(package(options.probe, packages, "1.1.0"), "更新")
        session.settle(4)
        session.button("Discard")
        session.until(lambda: session.plugin(NAME)["version"] == "1.1.0" and session.plugin(NAME)["running"], "updated")
        session.check(True, "updating goes on once the user agreed")

        database = session.command(cmd="get_state")["db_path"]
        session.check(not session.exit(wait=2), "closing waits for the answer")
        session.settle(4)
        session.shot("04-ask-exit")
        session.button("Cancel")
        session.settle(6)
        session.check(session.running() and session.plugin(NAME)["running"], "cancelling keeps Harken open")
        session.check(not session.exit(wait=2), "closing asks again")
        session.settle(4)
        session.pointer("reset", 0, 0)
        button = next(b for b in reversed(session.buttons()) if b["label"] == "Discard")["bounds"]
        for phase in ("hover", "down"):
            session.pointer(phase, (button[0] + button[2]) / 2, (button[1] + button[3]) / 2)
        try:
            session.pointer("up", (button[0] + button[2]) / 2, (button[1] + button[3]) / 2)
        except (TimeoutError, OSError):
            pass  # it has closed
        deadline = time.monotonic() + 20
        while session.running() and time.monotonic() < deadline:
            time.sleep(0.1)
        session.check(not session.running(), "Harken closes once the user agreed")
        session.close()

        # A file from the panel, with the left button: to another program, and into the list or a
        # playlist as long as Harken has not stepped aside, which it does like for any other drag.
        playlist = session.add_playlist(database, "Probe QA")
        floating = {"floating": 1, "floatX": 420, "floatY": 400, "floatW": 260, "floatH": 160}  # over the list
        session.remember(**{f"plugin.{NAME}.panel_{key}": value for key, value in floating.items()})
        sound = root / "carried/silence.wav"
        sound.parent.mkdir(exist_ok=True)
        with wave.open(str(sound), "wb") as audio:
            audio.setparams((1, 2, 8000, 0, "NONE", "not compressed"))
            audio.writeframes(bytes(16000))
        session.start()
        session.check(session.plugin(NAME)["running"], "running again")
        session.command(cmd="scan_folder", path=sound.parent.as_posix(), recursive=True)
        session.until(lambda: session.command(cmd="get_state")["total_count"] == 1, "the library has one file", 60)
        session.button("完成")
        session.command(cmd="clear_folder_filter")
        session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "drag", f"plugin.{NAME}.file": str(sound)})
        session.until(lambda: session.log(NAME)[-1:] == ["setting mode=drag"], "the setting arrives")

        def panel(right, down):
            rect = session.until(lambda: session.panel(NAME).get("rect"), "the panel is drawn")
            return rect[0] + right, rect[1] + down

        def carry(last=(-1, -1), stay=0.1):
            before = len(session.log(NAME))
            aside = session.carry(panel(30, 50), last, stay)
            session.until(lambda: len(session.log(NAME)) > before, "the plugin hears about it")
            time.sleep(0.5)
            return *aside, *session.log(NAME)[before:]

        session.check(session.panel(NAME)["floating"], "the panel floats over the list")
        playlists = session.places(PLAYLIST, playlist)
        session.check(len(playlists) == 2, "the playlist is in the sidebar and in the strip below", playlists)
        files = [(session.place(LIBRARY), "the list", "dropped 1 0"),
                 *((place, "a playlist", f"dropped 2 {playlist}") for place in playlists)]
        for place, name, dropped in files:
            done = carry(place)
            session.check(done == (False, False, "files not taken", dropped), f"{name} takes it", done)
        done = carry(panel(60, 60))
        session.check(done == (False, False, "files not taken"), "let go over the panel itself nothing happens", done)

        # The right button stays within Harken.
        for number, (place, name, dropped) in enumerate([*files, (session.place(PLAYER), "the main waveform", "dropped 4 0")]):
            before = len(session.log(NAME))
            session.drag(panel(30, 50), place, "right", 0.8, f"06-over-{number}")
            session.until(lambda: len(session.log(NAME)) > before, "the plugin hears about it")
            menus = session.command(cmd="menu_ui")["popups"]
            session.check(session.log(NAME)[before:] == [dropped] and not menus, f"{name} takes it from the right button, no menu opens",
                          (session.log(NAME)[before:], menus))
        before = len(session.log(NAME))
        session.drag(panel(30, 50), panel(60, 300), "right")
        time.sleep(0.5)
        session.check(len(session.log(NAME)) == before, "let go elsewhere nothing happens")

        # The list stands for what it shows.
        def shown():
            session.settle(10)
            return [place["target"] for place in session.plugins()["places"] if place["rect"][1] < playlists[1][1] and place["rect"][0] > playlists[0][0]]

        session.command(cmd="set_view_mode", mode="browser")
        browsing = shown()
        session.press((*playlists[1], *playlists[1]))
        opened = shown()
        session.command(cmd="set_view_mode", mode="database")
        session.check((browsing, opened, shown()) == ([], [PLAYLIST], [LIBRARY]), "the list is the library, the open playlist, or nothing in the file browser", (browsing, opened))

        done = carry(files[0][0], 1.5)
        session.check(done == (True, False, "files not taken"), "Harken steps aside after a moment, wherever the pointer is", done)
        program = OtherProgram(session.desktop)
        try:
            done = carry(stay=1.5)
            session.check(done == (True, True, "files taken") and [Path(file) for file in program.files] == [sound], "another program takes it", (done, program.files, program.entered))
        finally:
            program.close()
        session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "ok"}, save=True)

        # A crash on the plugin's own thread ends Harken; the next start leaves the plugin out.
        # Harken's crash message then waits for a click; the report is complete by that time.
        report = root / "temp/HarkenSearch_crash_info.txt"
        report.unlink(missing_ok=True)
        session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "thread-crash"}, save=True)
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline and not (report.exists() and "Dump file" in report.read_text(encoding="utf-8", errors="replace")):
            time.sleep(0.2)
        note = (root / "plugins/crashed.txt").read_text()
        session.close()
        session.checks.append("a crash on the plugin's own thread is traced back to it")
        assert note.startswith(NAME + "/1.1.0-"), note
        print("ok  " + session.checks[-1], flush=True)
        session.start()
        session.check(session.plugin(NAME)["problem"] == 7 and not session.plugin(NAME)["running"], "the next start leaves it out")
        session.open_settings()
        session.settle(4)
        session.shot("05-after-thread-crash")

        # Files damaged after installing: the card says so and installs the plugin again.
        session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "ok"}, save=True)
        session.click("plugin-next")  # 重新启用
        session.until(lambda: session.plugin(NAME)["running"], "switched on again")
        installed = Path(session.plugins()["folder"]) / session.plugin(NAME)["folder"]
        session.check(session.exit(), "Harken closes")
        (installed / "locale/en.json").write_bytes(b'{"hello":"jello"}')
        session.start()
        session.check(session.plugin(NAME)["problem"] == 1 and not session.plugin(NAME)["running"], "the damaged plugin stays off")
        session.open_settings()
        session.settle(4)
        session.shot("06-damaged")
        whole("重新安装")
        thread, picked = start_file_dialog_worker(session.desktop, session.identity["pid"],
                                                  package(options.probe, packages, "1.1.0"), out / "picker.json")
        session.click("plugin-next")
        thread.join(30)
        session.check(picked.get("passed"), "the card asks for the plugin package", picked)
        session.until(lambda: session.plugins()["offer"], "the package is looked at")
        session.settle(4)
        session.shot("07-reinstall-question")
        whole("重新安装")
        session.button("重新安装")
        session.until(lambda: session.plugin(NAME)["running"] and session.plugin(NAME)["problem"] == 0, "installed again")
        session.check(session.plugin(NAME)["version"] == "1.1.0", "it works again")

        # An installed plugin that wants a newer Harken, as after going back to an older one.
        installed = Path(session.plugins()["folder"]) / session.plugin(NAME)["folder"]
        session.check(session.exit(), "Harken closes")
        manifest = json.loads((installed / "plugin.json").read_text(encoding="utf-8"))
        (installed / "plugin.json").write_text(json.dumps({**manifest, "minHarken": "99.0.0"}, ensure_ascii=False), encoding="utf-8")
        session.start()
        session.check(session.plugin(NAME)["problem"] == 3, "it is not loaded")
        session.open_settings()
        session.settle(4)
        session.shot("08-installed-needs-harken")
        whole("更新 Harken")
        session.click("plugin-next")
        session.until(lambda: update_center() and not session.settings()["open"], "the card leads to the update center")
        session.check(True, "the card's update button opens the update center")
        session.command(cmd="update_notice", action="close")
        session.check(session.exit(), "Harken closes")
    finally:
        session.close()
    (out / "report.json").write_text(json.dumps({"exe_sha256": hashlib.sha256(session.exe.read_bytes()).hexdigest(), "checks": session.checks}, indent=2), encoding="utf-8")
    print(f"{len(session.checks)} checks passed")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True, help="the built PluginProbe library")
    parser.add_argument("--output", type=Path, required=True)
    raise SystemExit(run(parser.parse_args()))
