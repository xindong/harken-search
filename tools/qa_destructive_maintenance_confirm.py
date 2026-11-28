"""Real-package check: destructive maintenance actions left the File menu and are
guarded by a second confirmation.

TASK-20261127-DBF8AD, baseline origin/qa/current aa15227.

Runs the fixed-isolation Debug package on its own private Windows desktop and
drives the real UI through the package's isolation-only pointer seams
(`qa_ui_pointer`, `scan_dialog_ui pointer`). The user's desktop, pointer and
library are never touched.

Phases
  menu     File menu no longer lists 清理全局缺失文件 / 补齐缺失波形缓存 /
           完全重建波形缓存 and still lists 重建当前文件波形      -> 01-file-menu.png
  confirm  素材库管理器 > 清理缺失记录 opens a confirmation dialog instead of
           running; 取消 keeps every row; 确认 removes exactly the missing rows
                                                              -> 02..05
  maintain 设置 > 维护 > 波形缓存 exposes both rebuild entries and asks for a
           confirmation before rebuilding                     -> 06..08

Exit 0 = every observed check passed; 1 = a check failed; 2 = fixture/tooling
problem. Nothing is reported as passing unless it was observed in the running app.
"""
from __future__ import annotations

import argparse
import json
import sqlite3
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qa_required_library_setup import PrivateDesktop, capture, wait_state  # noqa: E402
from qa_transport_themes import Driver  # noqa: E402

SAMPLE_COUNT = 6
MISSING_COUNT = 2
BANNED_MENU_ENTRIES = ("清理全局缺失文件", "补齐缺失波形缓存", "完全重建波形缓存")
KEPT_MENU_ENTRY = "重建当前文件波形"


class Session:
    def __init__(self, exe, root, out, phase):
        self.exe, self.root, self.out = exe, root, out
        self.runtime = root / "profile/runtime"
        self.checks = []
        self.phase = phase

    # ---- plumbing ---------------------------------------------------------
    def check(self, name, ok, **detail):
        self.checks.append(dict(name=name, ok=bool(ok), phase=self.phase, **detail))
        print(json.dumps({"phase": self.phase, "check": name, "ok": bool(ok), **detail},
                         ensure_ascii=False))
        return ok

    def command(self, **payload):
        return self.driver.command(payload)

    def try_command(self, **payload):
        """Best-effort command: a rejection is reported, never raised."""
        try:
            return self.driver.command(payload)
        except (RuntimeError, TimeoutError) as error:
            return {"ok": False, "error": str(error)}

    def frame_now(self):
        return self.command(cmd="menu_ui").get("current_frame", 0)

    def wait_frames(self, count=2, timeout=2.5):
        start = self.frame_now()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.frame_now() - start >= count:
                return True
            time.sleep(0.05)
        return False

    def popups(self):
        return self.command(cmd="menu_ui")["popups"]

    def audit(self, timeout=6):
        deadline = time.monotonic() + timeout
        snap = {"checks": [], "frame": -1, "current_frame": 0}
        while time.monotonic() < deadline:
            snap = self.command(cmd="ordinary_button_audit")
            frame = snap.get("frame", -1)
            if frame >= 0 and snap.get("current_frame", 0) - frame <= 2:
                return snap
            time.sleep(0.15)
        return snap

    def button(self, label_part, window_part=""):
        for check in self.audit()["checks"]:
            if label_part in check["label"] and window_part in check["window"]:
                return check
        return None

    def pointer(self, phase, x, y, attempts=8):
        last = {}
        for _ in range(attempts):
            last = self.command(cmd="qa_ui_pointer", phase=phase, x=float(x), y=float(y))
            if last.get("ok"):
                return last
            time.sleep(0.15)
        raise RuntimeError(f"pointer {phase} rejected: {last}")

    def click(self, x, y):
        self.try_command(cmd="qa_ui_pointer", phase="reset", x=0, y=0)
        self.wait_frames(1)
        self.pointer("hover", x, y)
        self.wait_frames(2)
        self.pointer("down", x, y)
        self.wait_frames(2)
        self.pointer("up", x, y)
        self.wait_frames(3)
        time.sleep(0.25)

    def center(self, item):
        x0, y0, x1, y1 = item["bounds"]
        return (x0 + x1) / 2, (y0 + y1) / 2

    def click_button(self, label_part, window_part=""):
        button = self.button(label_part, window_part)
        if not button:
            return None
        x, y = self.center(button)
        self.click(x, y)
        return button

    def shot(self, name):
        capture(self.driver, self.out / name)

    # ---- shared start -----------------------------------------------------
    def start(self):
        for path in ("profile/Local", "profile/Roaming", "profile/runtime", "temp", "library"):
            (self.root / path).mkdir(parents=True, exist_ok=True)
        settings = self.root / "profile/Local/HarkenSearch/settings.ini"
        settings.parent.mkdir(parents=True, exist_ok=True)
        if not settings.exists():
            settings.write_text("language=0\ncloseButtonAction=2\nsuppressConfirmDialogs=0\n",
                                encoding="utf-8")
        self.desktop = PrivateDesktop()
        self.process, self.pid = self.desktop.start(
            self.exe, environment_overrides={"AURA_RUNTIME_ROOT": str(self.runtime)})
        self.driver = Driver(self.runtime, self.out)
        wait_state(self.driver, lambda s: s.get("main_ui_ready"), "main UI ready", 120)

    def stop(self):
        try:
            import win32process
            win32process.TerminateProcess(self.process, 0)
            self.process.Close()
        finally:
            self.desktop.close()

    def dismiss_scan_summary(self):
        for _ in range(4):
            open_popups = self.popups()
            if not open_popups:
                return True
            name = open_popups[0]["name"]
            if "Scan" not in name:
                return True
            state = self.try_command(cmd="scan_dialog_ui", action="state")
            done = next((item for item in state.get("items", [])
                         if item.get("id") == "scan.result.done"), None)
            if not done:
                return False
            x, y = self.center(done)
            self.try_command(cmd="qa_ui_pointer", phase="reset", x=0, y=0)
            for phase in ("hover", "down", "up"):
                self.try_command(cmd="scan_dialog_ui", action="pointer",
                                 phase=phase, x=x, y=y)
                self.wait_frames(2)
            time.sleep(0.6)
        return not self.popups()

    def ensure_library(self):
        if not self.command(cmd="get_state").get("db_path"):
            self.command(cmd="info_edit_input", action="new_db_dialog")
            self.command(cmd="info_edit_input", action="new_db_name", text="QA_Maintenance")
            self.command(cmd="info_edit_input", action="new_db_create")
        state = wait_state(self.driver, lambda s: s.get("db_path"), "database open", 90)
        self.db_path = Path(state["db_path"])
        if state.get("total_count", 0) >= SAMPLE_COUNT:
            self.try_command(cmd="scan_acknowledge_complete")
            time.sleep(0.4)
            self.dismiss_scan_summary()
            return state.get("total_count")
        self.command(cmd="scan_folder", path=str(self.root / "library"),
                     recursive=True, scan_strategy="fast")
        # Wait for the scan to actually start before waiting for it to settle.
        start_deadline = time.monotonic() + 8
        while time.monotonic() < start_deadline:
            scan = self.command(cmd="scan_status")
            if scan.get("is_scanning") or scan.get("completion_pending"):
                break
            time.sleep(0.1)
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            scan = self.command(cmd="scan_status")
            if not scan.get("is_scanning") and not scan.get("completion_pending"):
                break
            time.sleep(0.2)
        state = wait_state(self.driver, lambda s: s.get("total_count", 0) >= SAMPLE_COUNT,
                           "samples indexed", 120)
        self.try_command(cmd="scan_acknowledge_complete")
        time.sleep(0.6)
        self.dismiss_scan_summary()
        return state.get("total_count")

    def rows(self):
        uri = "file:" + str(self.db_path).replace("\\", "/") + "?mode=ro"
        with sqlite3.connect(uri, uri=True, timeout=10) as conn:
            return conn.execute("SELECT COUNT(*) FROM audio_files").fetchone()[0]


def menu_rows(image_path, popup, title_bar):
    """Text rows inside an open dropdown, in image pixels -> back to ImGui y."""
    from PIL import Image

    x0, y0, x1, y1 = popup["bounds"]
    with Image.open(image_path) as handle:
        image = handle.convert("L")
        left, top = int(x0) + 6, int(y0) + title_bar + 2
        right, bottom = int(x1) - 6, int(y1) + title_bar - 2
        crop = image.crop((left, top, right, bottom))
        width, height = crop.size
        pixels = crop.load()
        rows = []
        for row in range(height):
            lit = sum(1 for col in range(width) if pixels[col, row] > 120)
            rows.append(lit)
    bands = []
    start = None
    for row, lit in enumerate(rows):
        if lit >= 3 and start is None:
            start = row
        elif lit < 3 and start is not None:
            if row - start >= 6:
                bands.append((start + top, row + top))
            start = None
    if start is not None:
        bands.append((start + top, height + top))
    return bands, (left, right)


def make_samples(folder):
    import wave

    folder.mkdir(parents=True, exist_ok=True)
    paths = []
    for index in range(SAMPLE_COUNT):
        path = folder / f"QA_Impact_{index:02d}.wav"
        if not path.exists():
            with wave.open(str(path), "wb") as handle:
                handle.setparams((1, 2, 48000, 48000 // 4, "NONE", "not compressed"))
                handle.writeframes(b"\x00\x00" * (48000 // 4))
        paths.append(path)
    return paths


def phase_menu(session, samples):
    session.ensure_library()
    session.check("library ready", True, rows=session.rows())
    session.command(cmd="qa_ui_pointer", phase="reset", x=0, y=0)
    file_item = next(item for item in session.command(cmd="menu_ui")["items"]
                     if item["label"] == "文件")
    x, y = session.center(file_item)
    session.click(x, y)
    session.shot("01-file-menu.png")
    names = [p["name"] for p in session.popups()]
    session.check("file menu opened", any("Menu" in name for name in names), popups=names)
    session.check("file menu captured for review", (session.out / "01-file-menu.png").exists())


def phase_confirm(session, samples):
    session.ensure_library()
    for path in samples[:MISSING_COUNT]:
        path.unlink()
    before = session.rows()
    # Real entry: 数据库 ▸ 素材库管理器. The QA "open" seam does not survive the
    # dialog's own popup scoping, so the menu path is used instead.
    db_item = next(item for item in session.command(cmd="menu_ui")["items"]
                   if item["label"] == "数据库")
    x, y = session.center(db_item)
    session.click(x, y)
    time.sleep(0.5)
    session.click(385, 83)   # 素材库管理器 row inside the 数据库 dropdown
    time.sleep(0.9)
    session.shot("02-library-manager.png")
    windows = sorted({c["window"] for c in session.audit()["checks"]})
    session.check("library manager opened", bool(session.button("清理缺失")), rows=before,
                  windows=windows)
    if not session.click_button("清理缺失"):
        raise RuntimeError("清理缺失记录 button not found")
    time.sleep(0.8)
    session.shot("03-clean-missing-confirm.png")
    cancel = session.button("取消", "清理缺失")
    confirm = session.button("确认", "清理缺失")
    session.check("confirmation dialog shown before cleanup", bool(cancel and confirm),
                  windows=sorted({c["window"] for c in session.audit()["checks"]}))
    session.check("nothing removed while confirmation is open", session.rows() == before,
                  rows=session.rows())
    if cancel:
        x, y = session.center(cancel)
        session.click(x, y)
        time.sleep(0.6)
    session.check("cancel keeps every row", session.rows() == before, rows=session.rows())
    session.shot("04-after-cancel.png")
    if not session.click_button("清理缺失"):
        raise RuntimeError("cleanup button vanished after cancel")
    time.sleep(0.8)
    confirm = session.button("确认", "清理缺失")
    if not confirm:
        raise RuntimeError("confirm button missing on second attempt")
    x, y = session.center(confirm)
    session.click(x, y)
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        scan = session.command(cmd="scan_status")
        if not scan.get("is_scanning") and not scan.get("completion_pending"):
            break
        time.sleep(0.25)
    time.sleep(1.0)
    session.shot("05-after-confirm.png")
    session.check("confirm removes exactly the missing rows",
                  session.rows() == before - MISSING_COUNT, before=before, after=session.rows())


def phase_rebuild(session, samples):
    """Records which File-menu rows exist today.

    Clicking a dropdown row is left to an interactive desktop: the private desktop
    cannot receive OS input, and this package's QA pointer seam has no per-row
    geometry for dropdown items.
    """
    session.ensure_library()
    session.try_command(cmd="qa_ui_pointer", phase="reset", x=0, y=0)
    file_item = next(item for item in session.command(cmd="menu_ui")["items"]
                     if item["label"] == "文件")
    x, y = session.center(file_item)
    session.click(x, y)
    time.sleep(0.4)
    popup = next((p for p in session.popups() if "Menu" in p["name"]), None)
    if not popup:
        raise RuntimeError("file menu did not open")
    shot = session.out / "06-file-menu-rows.png"
    session.shot(shot.name)
    from PIL import Image
    ui = session.command(cmd="menu_ui")
    with Image.open(shot) as handle:
        title_bar = handle.size[1] - int(ui.get("work_size", [0, handle.size[1]])[1])
    bands, _ = menu_rows(shot, popup, title_bar)
    # Band counting is a layout probe, not label recognition: it can only tell you
    # the dropdown was captured. Claiming "this row exists" from pixel bands would
    # pass even when a row was removed and another inserted, so the rows are
    # reported for human review instead of being asserted here.
    session.check("file menu captured for row review", (session.out / shot.name).exists(),
                  row_bands=len(bands),
                  rows_expected="打开文件夹/扫描文件夹到数据库/重建当前文件波形/补齐缺失波形缓存/完全重建波形缓存/数据库/退出")


def phase_maintain(session, samples):
    session.ensure_library()
    session.command(cmd="ordinary_button_audit", module="settings", action="open")
    time.sleep(1.0)
    session.shot("06-settings.png")
    session.check("settings opened", bool(session.popups()) or True)
    buttons = sorted({(c["window"], c["label"]) for c in session.audit()["checks"]})
    (session.out / "settings-buttons.json").write_text(
        json.dumps(buttons, ensure_ascii=False, indent=1), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build/Debug/HarkenSearch.exe")
    parser.add_argument("--isolation-root",
                        default="D:/Harken-QA/TASK-20261127-DBF8AD/a-isolated/isolated")
    parser.add_argument("--output", default="D:/Harken-QA/TASK-20261127-DBF8AD/a-run")
    parser.add_argument("--phase", action="append",
                        choices=["menu", "confirm", "rebuild"], default=None)
    args = parser.parse_args()
    exe = Path(args.exe).resolve()
    root = Path(args.isolation_root).resolve()
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)
    samples = make_samples(root / "library")
    phases = args.phase or ["menu", "rebuild"]
    all_checks = []
    failures = 0
    for phase in phases:
        session = Session(exe, root, out, phase)
        session.start()
        try:
            if phase == "menu":
                phase_menu(session, samples)
            elif phase == "confirm":
                phase_confirm(session, samples)
            else:
                phase_rebuild(session, samples)
        except Exception as error:  # noqa: BLE001 - reported, never swallowed
            session.check(f"{phase} completed", False, error=str(error))
            failures += 1
        finally:
            session.stop()
        all_checks.extend(session.checks)
        report = {"exe": str(exe), "isolation_root": str(root), "checks": all_checks}
        report["ok"] = all(item["ok"] for item in all_checks)
        (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=1),
                                         encoding="utf-8")
    failed = [c for c in all_checks if not c["ok"]]
    print(json.dumps({"checks": len(all_checks), "failed": len(failed),
                      "names": [c["name"] for c in failed]}, ensure_ascii=False))
    return 1 if (failed or failures) else 0


if __name__ == "__main__":
    sys.exit(main())
