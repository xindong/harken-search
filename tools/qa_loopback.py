"""Use Harken Loopback in an isolated native build, with a real sound device.

Runs on a private desktop like qa_plugins.py. Harken plays a test tone on --device and Loopback
records that same device, so pick one nobody is listening to.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import shutil
import sqlite3
import struct
import subprocess
import time
import wave
from pathlib import Path

from PIL import Image

from qa_plugins import LIBRARY, PLAYER, PLAYLIST, OtherProgram, Session

NAME = "harken.loopback"
RED = (238, 91, 82)


def endpoint(name: str) -> tuple[str, str]:
    """Id and full name of the active playback device whose name contains `name`."""
    listed = subprocess.run(["powershell", "-NoProfile", "-Command", "[Console]::OutputEncoding = [Text.Encoding]::UTF8; "
                             "Get-PnpDevice -Class AudioEndpoint -Status OK | Select-Object FriendlyName, InstanceId | ConvertTo-Json"],
                            capture_output=True, text=True, encoding="utf-8", check=True).stdout
    found = [(device["InstanceId"].rsplit("\\", 1)[1].lower(), device["FriendlyName"]) for device in json.loads(listed)
             if name in device["FriendlyName"] and "{0.0.0." in device["InstanceId"]]
    assert len(found) == 1, f"{name} matches {found}"
    return found[0]


def tone(path: Path, seconds=30, gains=(4200, 1500, 2600, 0)):
    """503 Hz on the left and 901 Hz on the right, every second as loud as `gains` says."""
    with wave.open(str(path), "wb") as audio:
        audio.setparams((2, 2, 48000, 0, "NONE", "not compressed"))
        for second in range(seconds):
            gain = gains[second % len(gains)]
            audio.writeframes(b"".join(struct.pack("<hh", int(gain * math.sin(math.tau * 503 * at / 48000)), int(gain * math.sin(math.tau * 901 * at / 48000)))
                                       for at in range(48000)))


def level(samples: list[float], frequency: float) -> float:
    real = sum(value * math.cos(math.tau * frequency * at / 48000) for at, value in enumerate(samples))
    imaginary = sum(value * math.sin(math.tau * frequency * at / 48000) for at, value in enumerate(samples))
    return 2 * math.hypot(real, imaginary) / len(samples)


class Loopback(Session):
    device = ("", "")

    def log(self) -> list[str]:
        return super().log(NAME)

    def said(self, start: str, after=0, seconds=15) -> str:
        return self.until(lambda: next((line for line in reversed(self.log()[after:]) if line.startswith(start)), None), start, seconds)

    def rect(self):
        return self.until(lambda: (self.panel(NAME) or {}).get("visible") and self.panel(NAME).get("rect"), "the panel is there")

    def check_full_text(self, control, text):
        """In a narrow window the choice is cut off; pointing at it has to show all of it."""
        self.command(cmd="dock_viewport", width=716, height=638)
        self.settle(6)
        found = self.until(lambda: self.item(control), f"{control} is on the page")
        if found["bounds"][3] > found["clip"][3]:
            self.command(cmd="settings_ui", action="scroll", y=round(found["bounds"][1] - found["clip"][1] - 30))
            self.settle(4)
            found = self.item(control)
        left, top, right, bottom = found["bounds"]
        self.pointer("reset", 0, 0)
        self.pointer("hover", (left + right) / 2, (top + bottom) / 2)
        self.settle(6)
        tip, dialog = self.item("full-text"), self.settings()["bounds"]
        self.shot("04b-full-text")
        self.pointer("reset", 0, 0)
        self.check(tip is not None and tip["bounds"][0] >= 0 and tip["bounds"][2] <= 700, f"pointing at {control} shows {text}", tip)
        self.check(dialog[0] >= 0 and dialog[2] <= 700, "Settings stays inside a window made narrower", dialog)
        self.command(cmd="dock_viewport", width=1500, height=950)
        self.open_settings()  # at its usual size again
        self.settle(6)

    def check_panel_frame(self):
        """What the plugin draws into starts 12px off the frame around the panel."""
        content, frame = self.panel(NAME)["rect"], self.command(cmd="dock_state")["panels"]["mod-plugin-" + NAME]
        gap = content[0] - frame["label"]["x"]
        self.check(abs(gap - 12) <= 1.5, "the panel's contents are 12px off its frame", (content, frame))

    def button_at(self, index):
        """The buttons at the top right: 0 record, 1 export everything, 2 settings."""
        x, y = self.record()
        return x + 36 * index, y

    def export_all(self, path: Path) -> str:
        """Press the button and answer the Save dialog of Windows; returns the name it suggests."""
        import ctypes
        import win32con
        import win32gui

        def text(window):
            buffer = ctypes.create_unicode_buffer(260)
            ctypes.windll.user32.SendMessageW(window, win32con.WM_GETTEXT, 260, buffer)
            return buffer.value

        def name_field():
            found = []  # the dialog has other fields, too, and takes a moment to fill them in
            win32gui.EnumChildWindows(dialog, lambda child, _: found.append(child), None)
            return next((child for child in found if win32gui.GetClassName(child) == "Edit" and text(child).startswith("Harken Loopback")), None)

        x, y = self.button_at(1)
        self.pointer("reset", 0, 0)
        self.pointer("hover", x, y)
        self.pointer("down", x, y)
        self.command(cmd="qa_ui_pointer", phase="up", x=x, y=y, button="left")  # no frames while the dialog is open
        dialog = self.until(lambda: win32gui.FindWindow("#32770", None), "the Save dialog opens")
        name = self.until(name_field, "it suggests a name")
        suggested = text(name)
        time.sleep(0.5)
        win32gui.SendMessage(name, win32con.WM_SETTEXT, 0, str(path))
        win32gui.PostMessage(dialog, win32con.WM_COMMAND, win32con.IDOK, win32gui.GetDlgItem(dialog, win32con.IDOK))
        self.until(path.exists, f"{path.name} is saved", 30)
        return suggested

    def record(self):
        """Where the red button is, found by its colour."""
        path = self.shot("now", self.rect())
        with Image.open(path) as image:
            red = [(x, y) for y in range(min(60, image.height)) for x in range(image.width // 2, image.width)
                   if all(abs(a - b) < 12 for a, b in zip(image.getpixel((x, y))[:3], RED))]
        assert red, "no record button"
        return self.rect()[0] + sum(x for x, _ in red) / len(red), self.rect()[1] + sum(y for _, y in red) / len(red)

    def touch(self, x, y, button="left"):
        self.pointer("reset", 0, 0)
        self.pointer("hover", x, y)
        self.pointer("down", x, y, button)
        self.pointer("up", x, y, button)

    def gaps(self, name) -> list[int]:
        """Where a steady tone is missing in the spectrogram, in pixels from the left."""
        path = self.shot(name, self.rect())
        with Image.open(path) as image:
            middle = image.width // 3
            row = max(range(4, int(image.height * 0.55)), key=lambda y: sum(image.getpixel((middle, y))[:3]))
            return [x for x in range(image.width * 2 // 10, image.width * 7 // 10) if sum(image.getpixel((x, row))[:3]) < 150]

    def wheel(self, notches):
        import win32con
        import win32gui
        for _ in range(abs(notches)):
            win32gui.PostMessage(self.identity["hwnd"], win32con.WM_MOUSEWHEEL, 120 * (1 if notches > 0 else -1) << 16 & 0xFFFFFFFF, 0)
            self.settle(1)

    def at(self, share, height=0.6):
        left, top, right, bottom = self.rect()
        return left + (right - left) * share, top + (bottom - top) * height

    def select(self, first, last):
        before = len(self.log())
        self.drag(self.at(first), self.at(last))
        frames, start = [int(word) for word in self.said("Selected", before).split() if word.isdigit()]
        return start, frames

    def files(self):
        database = self.command(cmd="get_state")["db_path"]
        with sqlite3.connect(f"file:{database}?mode=ro", uri=True) as db:
            rows = db.execute("SELECT id, file_path FROM audio_files WHERE file_name LIKE 'Harken Loopback %' ORDER BY id").fetchall()
            members = {row[0] for row in db.execute("SELECT file_id FROM playlist_items")}
        return rows, members


def check_wave(session: Loopback, path: Path, frames: int, label: str):
    with wave.open(str(path), "rb") as audio:
        shape = (audio.getnchannels(), audio.getsampwidth(), audio.getframerate(), audio.getnframes())
        data = audio.readframes(audio.getnframes())
    session.check(shape == (2, 3, 48000, frames), f"{label}: {frames} frames, 48 kHz, 24 bit, stereo", shape)
    values = [int.from_bytes(data[at:at + 3], "little", signed=True) / 8388608 for at in range(0, len(data), 3)]
    best = max(range(0, max(1, frames - 24000), 12000), key=lambda at: level(values[at * 2:(at + 12000) * 2:2], 503))
    left, right = values[best * 2:(best + 24000) * 2:2], values[best * 2 + 1:(best + 24000) * 2:2]
    measured = [level(left, 503), level(right, 901), level(left, 901), level(right, 503)]
    session.check(min(measured[:2]) > 0.02 and max(measured[2:]) < 0.002, f"{label}: the tone, left and right not mixed up", measured)


def run(options) -> int:
    root, out = options.isolation_root.resolve(), options.output.resolve()
    for folder in ("plugins", "profile"):
        shutil.rmtree(root / folder, ignore_errors=True)
    session = Loopback(options.exe.resolve(), root, out)
    session.device = endpoint(options.device)
    sound = root / "sounds/tone.wav"
    sound.parent.mkdir(exist_ok=True)
    tone(sound)
    settings = root / "profile/Local/HarkenSearch/settings.ini"
    settings.parent.mkdir(parents=True, exist_ok=True)
    settings.write_text("\n".join(["showWelcomeOnStartup=0", "defaultPlayerPrompted=1", "closeButtonAction=2", "audioOutputDeviceIndex=0",
                                   f"audioOutputDeviceName={session.device[1]}", "diagnosticMode=1", "loopbackSeconds=120", "loopbackDisplay=1", ""]), encoding="utf-8")
    package = Path(shutil.copy2(options.package, root))
    try:
        session.start()
        session.command(cmd="plugins", open=str(package))
        session.until(lambda: session.plugins()["offer"], "the package is looked at")
        session.settle(4)
        session.shot("01-install")
        session.button("安装")
        session.until(lambda: (session.plugin(NAME) or {}).get("running"), "installed")
        values = session.plugins()["values"]
        session.check(values["plugin.harken.loopback.mode"] == "120" and values["plugin.harken.loopback.display"] == "1", "what was set in the trial version is kept")

        database = session.command(cmd="get_state")["db_path"]
        total = lambda: session.command(cmd="get_state")["total_count"]
        session.command(cmd="scan_folder", path=sound.parent.as_posix(), recursive=True)
        session.until(lambda: total() == 1, "the library has one file", 60)
        session.command(cmd="clear_folder_filter")

        # Settings: three choices through the real controls.
        session.unfold()
        page = session.settings()["page"]
        number = f"plugin.{NAME}.mode"

        def type_seconds(text=""):
            session.click(number + "-number")
            if text:
                session.command(cmd="info_edit_input", action="text", text=text)
                session.settle(3)
            for down in (True, False):
                session.command(cmd="settings_ui", action="key", key="Enter", down=down)
            session.settle(3)
            return session.edits().get(number)

        session.check((type_seconds("3"), type_seconds("25")) == ("5", "25"), "any number of seconds from five on", session.edits())
        for part in ("-more", "-less", "-less"):
            session.click(number + part)
        session.check(session.edits().get(number) == "20", "plus and minus", session.edits())
        session.click(number + "-instead")
        session.settle(3)
        session.shot("02-continuous")
        session.check((session.edits().get(number), type_seconds()) == ("0", "0"), "recording without a limit, until a number is typed", session.edits())
        session.click(number + "-instead")
        for control, option in (("plugin-display", "0"), ("plugin-source", session.device[0])):
            session.click(control)
            session.until(lambda: session.item("option-" + option), f"{control} offers it")
            if control == "plugin-source":
                session.shot("03-sources")
            session.click("option-" + option)
            session.settle(3)
        session.shot("04-settings")
        session.button("应用更改")
        session.settle(6)
        session.open_settings()
        session.check_full_text("plugin-source", session.device[1])
        session.click("plugin-next")
        session.rect()
        session.settle(6)
        values = session.plugins()["values"]
        session.check([values[f"plugin.{NAME}.{key}"] for key in ("mode", "display", "source")] == ["20", "0", session.device[0]], "the choices are kept")
        session.shot("05-empty")

        # A loop recording while Harken plays.
        place = session.record()
        session.touch(*place)
        session.said("Recording, 20 seconds")
        session.command(cmd="load_path", path=sound.as_posix())
        session.command(cmd="play")
        time.sleep(7)
        session.shot("06-recording")
        session.touch(*place)
        recorded = int(session.said("Recorded").split()[1])
        session.command(cmd="stop")
        session.check(48000 * 7 < recorded < 48000 * 20, "records as long as it was on", recorded)
        session.settle(30)
        session.shot("06b-recorded")

        start, frames = session.select(0.2, 0.6)
        session.check(abs(start - recorded * 0.2) < recorded * 0.01 and abs(frames - recorded * 0.4) < recorded * 0.01, "selects what is under the pointer", (start, frames, recorded))
        session.settle(20)
        session.shot("07-selected")

        # Into the library, from the top edge of the selection.
        session.carry(session.at(0.4, 0.08), session.place(LIBRARY))
        added = session.until(lambda: session.files()[0], "added to the library")
        session.settle(10)
        session.shot("08-in-the-list")
        path = Path(added[0][1])
        session.check(path.parent.name == "Harken Loopback" and path.parent.parent == Path(session.command(cmd="get_state")["db_path"]).parent, "the file is next to the library", str(path))
        check_wave(session, path, round(frames), "the added file")
        session.until(lambda: total() == 2, "the total follows")
        session.check(True, "the list shows the new total")

        # Onto the main waveform, with the right button: loaded, not playing, not in the library.
        def loaded(after=""):
            state = session.command(cmd="get_state")
            return state if "plugins/harken.loopback" in state["current_file"].replace("\\", "/") and state["current_file"] != after else None

        session.drag(session.at(0.4), session.place(PLAYER), button="right", stay=0.5, shot="09-card")
        part = session.until(loaded, "loaded")
        session.check(part["play_state"] != "playing" and len(session.files()[0]) == 1, "listening adds nothing and waits for Play", part["play_state"])
        session.settle(20)
        session.shot("10-in-the-waveform")

        # Out of Harken, from the bottom edge. Nothing more gets into the library.
        program = OtherProgram(session.desktop)
        try:
            aside = session.carry(session.at(0.4, 0.95), stay=0.8)
            session.check(aside == (True, True) and len(program.files) == 1 and Path(program.files[0]).parent.name == "Harken Loopback", "Harken steps aside and another program takes it", (aside, program.files, program.entered))
        finally:
            program.close()
        session.settle(20)
        check_wave(session, Path(program.files[0]), round(frames), "the dragged file")
        session.check(not session.panel(NAME)["floating"], "back again, the panel is still docked")
        session.check(len(session.files()[0]) == 1 and total() == 2, "dragging it out adds nothing to the library")

        # Everything: the button does not care about the selection, the right button does.
        whole = root / "everything.wav"
        whole.unlink(missing_ok=True)
        suggested = session.export_all(whole)
        session.check(suggested.startswith("Harken Loopback 20"), "a name is suggested", suggested)
        check_wave(session, whole, recorded, "everything")
        session.touch(*session.at(0.9))  # beside the selection: nothing is selected any more
        session.drag(session.at(0.9), session.place(PLAYER), button="right", stay=0.3)
        everything = session.until(lambda: loaded(part["current_file"]), "loaded")
        check_wave(session, Path(everything["current_file"]), recorded, "everything, without a selection")

        # The wheel goes into the detail.
        session.shot("11-everything", session.rect())
        session.pointer("hover", *session.at(0.3))
        session.wheel(25)
        session.settle(40)
        session.shot("12-zoomed", session.rect())

        # The menu, and something that is not saved.
        place = session.record()
        session.touch(*session.at(0.9), button="right")
        session.settle(6)
        session.shot("13-menu")
        session.touch(*session.at(0.02))
        session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "0"})
        before = len(session.log())
        session.touch(*place)
        session.said("Recording, 0 seconds", before)
        steady = root / "steady/steady.wav"
        steady.parent.mkdir(exist_ok=True)
        tone(steady, gains=(3000,))
        session.command(cmd="load_path", path=steady.as_posix())
        session.command(cmd="play")
        for part in ("a", "b", "c"):
            time.sleep(4)
            gaps = session.gaps(f"13{part}-continuous")
            session.check(not gaps, "the spectrogram has no gaps while recording", gaps)
        session.command(cmd="stop")
        session.touch(*place)
        session.said("Recorded", before)
        session.check(not session.exit(2), "Harken does not close over an unsaved recording")
        session.settle(6)
        session.shot("14-unsaved")
        session.button("返回")
        session.settle(4)
        session.check(session.running() and session.plugin(NAME)["running"], "going back keeps everything")

        # A source that is not there any more.
        session.command(cmd="plugins", set={f"plugin.{NAME}.source": "{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}"})
        session.touch(*session.record())  # the window came back from the tray, maximised
        session.settle(6)
        session.button("丢弃录音")
        session.settle(20)
        session.shot("15-no-source")
        session.check(any(line.startswith("Recording stopped: error=1") for line in session.log()), "a missing device is reported")
        session.check_panel_frame()
        session.check(session.exit(), "nothing unsaved, nothing asked")
        left = [path.name for path in (root / "profile").rglob("*.pcm")]
        session.check(not left, "no temporary recording is left", left)

        # After a restart, into a playlist in the sidebar.
        playlist = session.add_playlist(database, "Loopback QA")
        session.start()
        session.check(session.panel(NAME)["visible"], "the panel is back after a restart")
        session.command(cmd="plugins", set={f"plugin.{NAME}.source": session.device[0], f"plugin.{NAME}.mode": "60"})
        before = len(session.log())
        place = session.record()
        session.touch(*place)
        session.command(cmd="load_path", path=sound.as_posix())
        session.command(cmd="play")
        time.sleep(4)
        session.touch(*place)
        session.said("Recorded", before)
        session.command(cmd="stop")
        session.select(0.1, 0.9)
        session.drag(session.at(0.5), session.place(PLAYLIST, playlist), "right", 0.4, "16-over-the-playlist")
        session.until(lambda: len(session.files()[0]) == 2, "added")
        rows, members = session.files()
        session.check(members == {rows[-1][0]}, "only the second file is in the playlist", (rows, members))
        session.settle(10)
        session.shot("16-in-the-playlist")

        # With the playlist open, the list is the playlist.
        others = session.places(PLAYLIST, playlist)
        session.press((*others[0], *others[0]))
        count = lambda: session.command(cmd="get_state")["result_count"]
        session.until(lambda: count() == 1, "the playlist is open")
        opened = next(place for place in session.places(PLAYLIST, playlist) if place not in others)
        session.drag(session.at(0.5), opened, "right", 0.4, "17-over-the-open-playlist")
        session.until(lambda: count() == 2, "the open playlist shows the file")
        rows, members = session.files()
        session.check(len(rows) == 3 and members == {row[0] for row in rows[1:]}, "dropped on the list of an open playlist it is in that playlist", (rows, members))
        session.command(cmd="set_view_mode", mode="database")

        # The gear; then switching it off and uninstalling it over something unsaved.
        session.touch(*session.button_at(2))
        session.until(lambda: session.settings()["open"] and session.item("plugin-mode"), "the gear opens its settings")
        session.settle(4)
        session.shot("18-from-the-gear")
        session.check(session.settings()["page"] == page, "the gear opens its settings, on the page for plugins")
        session.command(cmd="plugins", set={f"plugin.{NAME}.mode": "0"})
        session.settle(3)
        session.command(cmd="settings_ui", action="page", page="plugins")
        session.settle(3)
        session.click("plugin-next")
        before = len(session.log())
        session.touch(*place)
        session.said("Recording, 0 seconds", before)
        time.sleep(2)
        session.open_settings()
        session.click("plugin-switch")
        session.settle(8)
        session.shot("19-switching-off")
        session.check(session.plugin(NAME)["running"], "it waits for an answer")
        session.button("返回")
        session.settle(4)
        session.check(session.plugin(NAME)["running"] and not session.plugin(NAME)["stopping"], "going back leaves it on")
        if not session.item("plugin-remove"):
            session.click("plugin-more")
            session.settle(3)
        session.click("plugin-remove")
        session.settle(4)
        session.button("卸载")
        session.settle(6)
        session.button("丢弃录音")
        session.until(lambda: not session.plugin(NAME), "uninstalled")
        session.settle(4)
        session.shot("20-uninstalled")
        session.check(all(Path(row[1]).is_file() for row in session.files()[0]) and len(session.files()[0]) == 3, "uninstalling leaves the files alone")
        session.check(session.exit(), "Harken closes")
    finally:
        session.close()
    (out / "report.json").write_text(json.dumps({
        "exe": str(session.exe), "exe_sha256": hashlib.sha256(session.exe.read_bytes()).hexdigest(),
        "package_sha256": hashlib.sha256(package.read_bytes()).hexdigest(), "device": session.device[1], "checks": session.checks}, indent=2), encoding="utf-8")
    print(f"{len(session.checks)} checks passed")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--device", required=True, help="part of a playback device's name")
    parser.add_argument("--output", type=Path, required=True)
    raise SystemExit(run(parser.parse_args()))
