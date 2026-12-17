"""Walk a plugin through its whole life in an isolated native build.

Runs on a private desktop with its own input queue: the user's desktop, mouse and installed
Harken are untouched. Every click goes through the same controls a user would press.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import time
import zipfile
from pathlib import Path

from PIL import Image

from qa_fresh_result_driver import FreshResultDriver
from qa_required_library_setup import PrivateDesktop, capture, wait_state


class Session:
    def __init__(self, exe: Path, root: Path, out: Path):
        self.exe, self.root, self.out = exe, root, out
        self.runtime = root / "profile/runtime"
        for folder in (self.runtime, root / "temp", out):
            folder.mkdir(parents=True, exist_ok=True)
        self.driver = FreshResultDriver(self.runtime, out)
        self.desktop = self.process = self.identity = None
        self.checks: list[str] = []

    def command(self, **payload):
        return self.driver.command(payload)

    def check(self, condition, label: str, detail=None):
        if not condition:
            self.shot("failed")
            raise AssertionError(f"{label}: {detail if detail is not None else self.plugins()}")
        self.checks.append(label)
        print("ok  " + label, flush=True)

    # --- the application -------------------------------------------------

    def environment(self):
        return {"LOCALAPPDATA": str(self.root / "profile/Local"), "APPDATA": str(self.root / "profile/Roaming"),
                "AURA_RUNTIME_ROOT": str(self.runtime), "TEMP": str(self.root / "temp"), "TMP": str(self.root / "temp"),
                "AURA_DISABLE_SINGLE_INSTANCE": "0", "AURA_SINGLE_INSTANCE": "1"}

    def start_again(self, *arguments) -> int:
        """What a double click does while Harken is running; returns the second one's exit code."""
        import win32event
        import win32process
        process, _ = self.desktop.start(self.exe, arguments, self.environment())
        win32event.WaitForSingleObject(process, 20000)
        return win32process.GetExitCodeProcess(process)

    def drop(self, *files):
        """What Explorer does when files are dropped on the window."""
        import ctypes
        import win32con
        import win32gui
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GlobalAlloc.restype = kernel.GlobalLock.restype = ctypes.c_void_p
        kernel.GlobalLock.argtypes = kernel.GlobalUnlock.argtypes = [ctypes.c_void_p]
        names = "\0".join(str(file) for file in files) + "\0\0"
        data = struct.pack("<IiiII", 20, 10, 10, 0, 1) + names.encode("utf-16-le")
        memory = kernel.GlobalAlloc(0x2042, len(data))  # movable, zeroed, shared
        ctypes.memmove(kernel.GlobalLock(memory), data, len(data))
        kernel.GlobalUnlock(memory)
        win32gui.PostMessage(self.identity["hwnd"], win32con.WM_DROPFILES, memory, 0)

    def start(self, *arguments):
        self.desktop = PrivateDesktop()
        self.process, pid = self.desktop.start(self.exe, arguments, self.environment())
        self.identity = self.driver.command({"cmd": "magic_eq_identity"}, 90)
        assert self.identity["pid"] == pid and Path(self.identity["isolation_root"]).resolve() == self.root.resolve(), self.identity
        ready = wait_state(self.driver, lambda s: s["main_ui_ready"], "start", 120)
        if not ready["db_path"]:
            wait_state(self.driver, lambda s: s["new_db_dialog_open"], "new library", 30)
            self.command(cmd="info_edit_input", action="new_db_name", text="Plugins")
            time.sleep(0.2)
            self.command(cmd="info_edit_input", action="new_db_create")
            wait_state(self.driver, lambda s: bool(s["db_path"]) and not s["new_db_dialog_open"], "library", 60)
        self.command(cmd="plugins", single_window=True)
        self.command(cmd="dock_viewport", width=1500, height=950)
        time.sleep(0.6)

    def running(self) -> bool:
        import win32con
        import win32event
        return win32event.WaitForSingleObject(self.process, 0) == win32con.WAIT_TIMEOUT

    def exit(self, wait=20) -> bool:
        import win32con
        import win32event
        self.command(cmd="info_edit_input", action="tray_exit")
        gone = win32event.WaitForSingleObject(self.process, int(wait * 1000)) == win32con.WAIT_OBJECT_0
        if gone:
            self.close()
        return gone

    def close(self):
        import win32process
        if self.process is None:
            return
        if self.running():
            win32process.TerminateProcess(self.process, 1)
            time.sleep(0.5)
        self.process.Close()
        self.desktop.close()
        self.process = self.desktop = None
        (self.runtime / "qa_cmd.json").unlink(missing_ok=True)  # sent, but never read

    # --- looking ---------------------------------------------------------

    def plugins(self):
        return self.command(cmd="plugins")

    def plugin(self, name):
        return next((item for item in self.plugins()["plugins"] if item["id"] == name), None)

    def panel(self, name):
        return next((item for item in self.plugins()["panels"] if item["module"] == "mod-plugin-" + name), None)

    def settings(self):
        return self.command(cmd="settings_ui")

    def settle(self, frames=3):
        first = self.command(cmd="menu_ui")["current_frame"]
        while self.command(cmd="menu_ui")["current_frame"] < first + frames:
            time.sleep(0.03)

    def until(self, look, label, seconds=15):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            value = look()
            if value:
                return value
            time.sleep(0.05)
        self.shot("failed")
        raise AssertionError(f"{label}: {self.plugins()}")

    def shot(self, name, crop=None):
        path = self.out / f"{name}.png"
        capture(self.driver, path)
        if crop:
            with Image.open(path) as image:
                image.crop(tuple(round(value) for value in crop)).save(path)
        return path

    # --- doing -----------------------------------------------------------

    def press(self, bounds):
        left, top, right, bottom = bounds
        self.pointer("reset", 0, 0)
        for phase in ("hover", "down", "up"):
            self.pointer(phase, (left + right) / 2, (top + bottom) / 2)
        self.settle(2)

    def pointer(self, phase, x, y, button="left"):
        for _ in range(8):
            try:
                self.command(cmd="qa_ui_pointer", phase=phase, x=float(x), y=float(y), button=button)
                break
            except RuntimeError:
                if phase == "reset":
                    break
                time.sleep(0.1)
        else:
            raise AssertionError(f"pointer {phase} was refused")
        self.settle(2)

    def item(self, name):
        return next((entry for entry in self.settings()["items"] if entry["id"] == name), None)

    def click(self, name):
        found = self.until(lambda: self.item(name), f"{name} is on the page")
        self.press(found["bounds"])

    def buttons(self):
        self.command(cmd="ordinary_button_audit")
        self.settle(4)
        return self.command(cmd="ordinary_button_audit")["checks"]

    def button(self, label):
        # The last one drawn is the one on top.
        found = self.until(lambda: next((b for b in reversed(self.buttons()) if b["label"] == label), None), f"button {label}")
        self.press(found["bounds"])

    def open_settings(self, page="plugins"):
        if not self.settings()["open"]:
            self.command(cmd="ordinary_button_window", module="settings", action="open")
            self.until(lambda: self.settings()["open"], "settings open")
        self.command(cmd="settings_ui", action="resize", width=1120, height=760)
        self.command(cmd="settings_ui", action="page", page=page)
        self.settle()

    def view_menu(self):
        menu = next(item for item in self.command(cmd="menu_ui")["items"] if item["label"] in ("视图", "View", "表示"))
        self.press(menu["bounds"])
        return self.until(lambda: self.command(cmd="menu_ui")["popups"], "view menu")[0]


def next_version(package: Path, version: str) -> Path:
    """The same plugin with another version number."""
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "sdk/tools"))
    import pack_plugin
    with zipfile.ZipFile(package) as source:
        files = {name: source.read(name) for name in source.namelist() if not name.startswith("files.json")}
    manifest = json.loads(files["plugin.json"])
    manifest["version"] = version
    files["plugin.json"] = json.dumps(manifest, ensure_ascii=False).encode()
    path = package.with_name(f"{package.stem.split('-')[0]}-{version}-win-x64.harkenplugin")
    pack_plugin.write(path, files)
    return path


def run(options) -> int:
    root, out = options.isolation_root.resolve(), options.output.resolve()
    if options.fresh and root.exists():
        shutil.rmtree(root / "plugins", ignore_errors=True)
        shutil.rmtree(root / "profile", ignore_errors=True)
    session = Session(options.exe.resolve(), root, out)
    packages = root / "packages"
    packages.mkdir(parents=True, exist_ok=True)
    first = Path(shutil.copy2(options.package, packages))
    second = next_version(first, "0.2.0")
    with zipfile.ZipFile(first) as source:
        name = json.loads(source.read("plugin.json"))["id"]
    broken = packages / "broken.harkenplugin"
    data = bytearray(first.read_bytes())
    data[len(data) // 2] ^= 1
    broken.write_bytes(data)

    try:
        session.start()
        session.check(not (root / "plugins").exists() and not session.plugins()["plugins"], "nothing is created while no plugin is installed")
        session.open_settings()
        session.shot("01-empty")

        # A damaged package changes nothing.
        session.command(cmd="plugins", open=str(broken))
        session.until(lambda: session.plugins()["offer"], "the broken package is looked at")
        session.settle(4)
        session.shot("02-broken")
        session.button("关闭")
        session.check(not session.plugins()["plugins"] and not session.plugins()["offer"], "a damaged package is refused")

        session.command(cmd="plugins", open=str(first))
        session.until(lambda: session.plugins()["offer"], "the package is looked at")
        session.settle(4)
        session.shot("03-install")
        session.button("安装")
        session.until(lambda: (session.plugin(name) or {}).get("running"), "installed")
        session.check(session.panel(name)["running"] and not session.panel(name)["visible"], "installing starts it without opening anything")
        session.settle(4)
        session.shot("04-installed")
        session.click("plugin-details")
        session.settle(3)
        session.shot("05-details")

        session.click("plugin-next")  # 打开
        panel = session.until(lambda: (session.panel(name) or {}).get("visible") and session.panel(name).get("rect") and session.panel(name), "the panel opens")
        session.check(not session.settings()["open"], "opening the panel leaves Settings")
        session.settle(6)
        panel = session.panel(name)
        session.shot("06-panel")
        session.shot("07-panel-close", panel["rect"])
        session.button("加一下")
        session.until(lambda: session.plugins()["values"].get(f"plugin.{name}.count") == "1", "the button counts")
        session.check(True, "a click in the panel reaches the plugin and its value is kept")

        menu = session.view_menu()
        session.settle(3)
        session.shot("08-view-menu", menu["bounds"])
        session.command(cmd="settings_ui", action="key", key="Escape", down=True)
        session.command(cmd="settings_ui", action="key", key="Escape", down=False)

        # Its own settings page.
        session.open_settings()
        session.click("nav-" + name)
        session.settle(4)
        session.shot("09-own-settings")
        session.click("plugin-step")
        session.settle(3)
        session.command(cmd="settings_ui", action="key", key="Escape", down=True)
        session.command(cmd="settings_ui", action="key", key="Escape", down=False)
        session.settle(3)

        # Off: panel, menu entry and settings page are gone; on: back where it was.
        session.open_settings()
        session.click("plugin-switch")
        session.until(lambda: not session.plugin(name)["running"], "switched off")
        session.settle(4)
        session.check(not session.panel(name)["visible"] and not session.item("nav-" + name), "switching off takes the panel and the settings page away")
        session.shot("10-off")
        session.click("plugin-switch")
        session.until(lambda: session.plugin(name)["running"], "switched on")
        session.settle(4)
        session.check(session.panel(name)["visible"] and session.panel(name)["side"] == panel["side"], "switching on puts the panel back")

        # Update while it runs.
        session.command(cmd="plugins", open=str(second))
        session.until(lambda: session.plugins()["offer"], "the update is looked at")
        session.settle(4)
        session.shot("11-update")
        session.button("更新")
        session.until(lambda: session.plugin(name)["version"] == "0.2.0" and session.plugin(name)["running"], "updated")
        values = session.plugins()["values"]
        session.check(values.get(f"plugin.{name}.count") == "1" and session.panel(name)["visible"], "updating keeps the value and the place")

        session.check(session.exit(), "Harken closes without asking")
        session.start()
        session.check(session.plugin(name)["running"] and session.plugin(name)["version"] == "0.2.0" and session.panel(name)["visible"],
                      "the plugin is back after a restart")
        folders = [folder.name for folder in (root / "plugins" / name).iterdir()]
        session.check(len(folders) == 1 and folders[0].startswith("0.2.0-"), "the old version is gone from disk", folders)
        session.settle(6)
        session.shot("12-restarted")

        session.open_settings()
        session.click("plugin-details")
        session.settle(3)
        session.click("plugin-remove")
        session.settle(4)
        session.shot("13-remove")
        session.button("卸载")
        session.until(lambda: not session.plugin(name), "removed")
        session.check(not session.panel(name)["visible"] and session.plugins()["values"].get(f"plugin.{name}.count") == "1",
                      "uninstalling keeps the settings")
        session.exit()
        session.start(str(first))
        session.until(lambda: session.plugins()["offer"], "a package given at the start is looked at", 30)
        session.check(not (root / "plugins" / name).exists() or not list((root / "plugins" / name).iterdir()), "uninstalled files are gone")
        session.settle(4)
        session.shot("14-opened-from-file")
        session.button("取消")
        session.until(lambda: not session.plugins()["offer"], "declined")
        code = session.start_again(str(first))
        session.until(lambda: session.plugins()["offer"], "a package opened while Harken is running is looked at")
        session.check(code == 0 and session.plugins()["offer"]["id"] == name, "a second start hands the package over", code)
        session.button("取消")
        session.until(lambda: not session.plugins()["offer"], "declined")
        session.drop(second)
        session.until(lambda: session.plugins()["offer"], "a package dropped on the window is looked at")
        session.check(session.plugins()["offer"]["version"] == "0.2.0" and not session.plugins()["plugins"], "dropping a package asks first")
        session.settle(4)
        session.button("取消")
        session.check(session.exit(), "Harken closes")
    finally:
        session.close()
    (out / "report.json").write_text(json.dumps({"exe": str(session.exe), "exe_sha256": hashlib.sha256(session.exe.read_bytes()).hexdigest(),
                                                 "package_sha256": hashlib.sha256(first.read_bytes()).hexdigest(), "checks": session.checks}, indent=2), encoding="utf-8")
    print(f"{len(session.checks)} checks passed")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--package", type=Path, required=True, help="a package built from sdk/template")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--fresh", action="store_true", help="start from an empty profile")
    raise SystemExit(run(parser.parse_args()))
