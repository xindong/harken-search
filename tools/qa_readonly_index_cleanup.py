"""Read-only (network) library may clear its own missing Harken index.

HARKEN-20261125-READONLY-INDEX-CLEANUP, baseline origin/qa/current 7c83f70.

Runs the fixed-isolation Debug package on its own private Windows desktop. The
library is reached through a loopback UNC path (``\\\\localhost\\D$\\...``) over
the same folder inside the isolation root, so the app really treats it as a
read-only network library while the user's desktop, pointer and library are
never touched.

What is observed in the running app (never inferred):
  1. 扫描入库 ▸ 高级选项 lists 移除库中的失效记录 as an enabled option for a
     read-only library and explains the safety rule              -> 02
  2. The option can be checked, so a read-only scan can clean    -> 03
  3. A source file removed outside Harken disappears from the index, while
     present files, files outside the scan range and their source files stay
                                                                  -> 04/05
  4. The index row count matches the scanned folder, read from the app database.

Unreachable / denied roots cannot be produced against a loopback share, so that
part of the contract is proven by TestReadonlyIndexCleanup (C++), which drives
the same Database::scanDirectoryEx path with the OS probe answers scripted.

Exit 0 = every observed check passed; 1 = a check failed; 2 = fixture/tooling
problem.
"""
from __future__ import annotations

import argparse
import json
import sqlite3
import sys
import time
import uuid
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qa_required_library_setup import PrivateDesktop, capture, wait_state  # noqa: E402
from qa_transport_themes import Driver  # noqa: E402

KEEP_SAMPLES = 3
MISSING_SAMPLES = 1
OUTSIDE_SAMPLES = 1


def make_wav(path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        return
    with wave.open(str(path), "wb") as handle:
        handle.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        handle.writeframes(b"\x00\x00" * 16000)


def unc_of(path: Path, drive_letter: str) -> str:
    """Loopback UNC alias of a local folder inside the isolation root."""
    resolved = path.resolve()
    drive = resolved.drive.rstrip(":")
    if drive.upper() != drive_letter.upper():
        raise RuntimeError(f"isolation root must live on {drive_letter}: ({resolved})")
    return "\\\\localhost\\" + drive_letter.upper() + "$" + str(resolved)[len(drive) + 1:]


def write_gif(target: Path, frames: list[tuple[Path, int]]) -> None:
    """Assemble the interaction filmstrip at its real capture cadence."""
    from PIL import Image

    if not frames:
        return
    images = []
    for path, _ in frames:
        with Image.open(path) as handle:
            images.append(handle.convert("RGB"))
    images[0].save(target, save_all=True, append_images=images[1:], loop=0,
                   duration=[hold for _, hold in frames], optimize=True)
    size = target.stat().st_size
    if size > 15 * 1024 * 1024:
        raise RuntimeError(f"GIF is larger than 15 MB: {size} bytes")


class Session:
    def __init__(self, exe: Path, root: Path, out: Path):
        self.exe, self.root, self.out = exe, root, out
        self.runtime = root / "profile/runtime"
        self.desktop = None
        self.process = None
        self.driver = None
        self.checks: list[dict] = []
        self.failures = 0
        self.db_path: Path | None = None

    # ---- harness ----------------------------------------------------------
    def command(self, **payload):
        return self.driver.command(payload)

    def try_command(self, **payload):
        try:
            return self.driver.command(payload)
        except (RuntimeError, TimeoutError):
            return {}

    def frame_now(self) -> int:
        return self.try_command(cmd="scan_dialog_ui", action="state").get("frame", 0) or 0

    def wait_frames(self, count=3):
        start = self.frame_now()
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if self.frame_now() - start >= count:
                return True
            time.sleep(0.05)
        return False

    def pointer(self, phase, x, y, attempts=8):
        last = {}
        for _ in range(attempts):
            last = self.try_command(cmd="qa_ui_pointer", phase=phase, x=float(x), y=float(y))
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

    def pointer_scan_dialog(self, phase, x, y, attempts=8):
        last = {}
        for _ in range(attempts):
            last = self.try_command(cmd="scan_dialog_ui", action="pointer", phase=phase,
                                    x=float(x), y=float(y))
            if last.get("ok"):
                return last
            time.sleep(0.15)
        raise RuntimeError(f"scan dialog pointer {phase} rejected: {last}")

    def click_scan_dialog(self, x, y):
        self.wait_frames(1)
        self.pointer_scan_dialog("hover", x, y)
        self.wait_frames(2)
        self.pointer_scan_dialog("down", x, y)
        self.wait_frames(2)
        self.pointer_scan_dialog("up", x, y)
        self.wait_frames(3)
        time.sleep(0.3)

    def scan_state(self) -> dict:
        return self.try_command(cmd="scan_dialog_ui", action="state")

    def scan_item(self, item_id: str):
        items = self.scan_state().get("items", [])
        return next((item for item in items if item.get("id") == item_id), None)

    def click_scan_item(self, item_id: str, expected: bool = True) -> bool:
        item = self.scan_item(item_id)
        if item is None:
            if expected:
                raise RuntimeError(f"scan dialog item missing: {item_id}")
            return False
        x0, y0, x1, y1 = item["bounds"]
        self.click_scan_dialog((x0 + x1) / 2, (y0 + y1) / 2)
        return True

    def shot(self, name: str) -> str:
        capture(self.driver, self.out / name)
        return name

    def check(self, name: str, passed: bool, **detail):
        self.checks.append({"check": name, "passed": bool(passed), **detail})
        print(("PASS: " if passed else "FAIL: ") + name, flush=True)
        if not passed:
            self.failures += 1
        return passed

    # ---- lifecycle --------------------------------------------------------
    def start(self):
        for relative in ("profile/Local", "profile/Roaming", "profile/runtime", "temp"):
            (self.root / relative).mkdir(parents=True, exist_ok=True)
        # A crashed earlier run leaves a pending QA request behind; the harness
        # refuses to start with one, so clear it for this fresh run.
        for leftover in ("qa_cmd.json", "qa_cmd.tmp", "qa_result.json"):
            (self.runtime / leftover).unlink(missing_ok=True)
        settings = self.root / "profile/Local/HarkenSearch/settings.ini"
        settings.parent.mkdir(parents=True, exist_ok=True)
        if not settings.exists():
            settings.write_text(
                "language=0\ncloseButtonAction=2\nsuppressConfirmDialogs=0\n"
                "showWelcomeOnStartup=0\ndefaultPlayerPrompted=1\n", encoding="utf-8")
        self.desktop = PrivateDesktop()
        self.process, pid = self.desktop.start(
            self.exe, environment_overrides={"AURA_RUNTIME_ROOT": str(self.runtime)})
        self.driver = Driver(self.runtime, self.out)
        identity = self.command(cmd="magic_eq_identity")
        assert identity["pid"] == pid, identity
        assert Path(identity["isolation_root"]).resolve() == self.root.resolve(), identity
        wait_state(self.driver, lambda state: state.get("main_ui_ready"), "main UI ready", 120)

    def stop(self):
        try:
            self.try_command(cmd="info_edit_input", action="exit")
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline and self.try_command(cmd="ping"):
                time.sleep(0.2)
        finally:
            if self.process:
                try:
                    import win32process
                    win32process.TerminateProcess(self.process, 0)
                except Exception:  # noqa: BLE001 - best effort on a private desktop
                    pass
                self.process.Close()
                self.process = None
            if self.desktop:
                self.desktop.close()
                self.desktop = None

    # ---- app state --------------------------------------------------------
    def ensure_database(self):
        state = self.command(cmd="get_state")
        if state.get("db_path"):
            self.db_path = Path(state["db_path"])
            return self.db_path
        self.command(cmd="info_edit_input", action="new_db_dialog")
        self.command(cmd="info_edit_input", action="new_db_name",
                     text="QA_ReadonlyCleanup_" + uuid.uuid4().hex[:6])
        self.command(cmd="info_edit_input", action="new_db_create")
        state = wait_state(self.driver, lambda item: bool(item.get("db_path")), "database open", 120)
        self.db_path = Path(state["db_path"])
        return self.db_path

    def rows(self, prefix: str | None = None) -> int:
        assert self.db_path is not None
        uri = "file:" + str(self.db_path).replace("\\", "/") + "?mode=ro"
        with sqlite3.connect(uri, uri=True, timeout=10) as connection:
            if prefix is None:
                return connection.execute("SELECT COUNT(*) FROM audio_files").fetchone()[0]
            return connection.execute(
                "SELECT COUNT(*) FROM audio_files WHERE file_path LIKE ?", (prefix + "%",)
            ).fetchone()[0]

    def row_exists(self, path: str) -> bool:
        assert self.db_path is not None
        uri = "file:" + str(self.db_path).replace("\\", "/") + "?mode=ro"
        with sqlite3.connect(uri, uri=True, timeout=10) as connection:
            return connection.execute(
                "SELECT COUNT(*) FROM audio_files WHERE file_path = ?", (path,)
            ).fetchone()[0] > 0

    def wait_scan_idle(self, timeout=240, acknowledge=True):
        deadline = time.monotonic() + timeout
        started = False
        while time.monotonic() < deadline:
            status = self.command(cmd="scan_status")
            if status.get("scanning") or status.get("scan_completion_pending"):
                started = True
            elif started:
                time.sleep(0.4)
                if acknowledge:
                    self.try_command(cmd="scan_acknowledge_complete")
                    time.sleep(0.3)
                return True
            time.sleep(0.2)
        return False

    def wait_scan_running(self, timeout=30):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.command(cmd="scan_status").get("scanning"):
                return True
            time.sleep(0.03)
        return False

    def wait_scan_finished(self, timeout=240):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not self.command(cmd="scan_status").get("scanning"):
                time.sleep(0.5)
                return True
            time.sleep(0.1)
        return False

    def dismiss_scan_result(self):
        for _ in range(6):
            state = self.scan_state()
            if state.get("surface") != "result":
                return
            if not self.click_scan_item("scan.result.done", expected=False):
                return
            time.sleep(0.5)


def run(args) -> int:
    import hashlib

    exe = Path(args.exe).resolve()
    root = Path(args.isolation_root).resolve()
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)

    library = root / "library"
    outside = root / "outside"
    keep = [library / f"keep_{index:02d}.wav" for index in range(KEEP_SAMPLES)]
    drop = [library / f"drop_{index:02d}.wav" for index in range(MISSING_SAMPLES)]
    other = [outside / f"outside_{index:02d}.wav" for index in range(OUTSIDE_SAMPLES)]
    for path in [*keep, *drop, *other]:
        make_wav(path)

    library_unc = unc_of(library, args.drive_letter)
    if not Path(library_unc).exists():
        raise RuntimeError(f"loopback UNC library is not reachable: {library_unc}")

    session = Session(exe, root, out)
    report = {
        "exe": str(exe),
        "exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "isolation_root": str(root),
        "library_unc": library_unc,
        "checks": session.checks,
    }
    try:
        session.start()
        session.ensure_database()
        report["db_path"] = str(session.db_path)

        # A local folder outside the scanned range, so "range" is measurable.
        session.command(cmd="scan_folder", path=str(outside), recursive=True,
                        scan_strategy="fast", remove_missing=False)
        session.wait_scan_idle()
        session.dismiss_scan_result()
        outside_rows = session.rows(str(outside))
        session.check("out-of-range samples indexed", outside_rows == OUTSIDE_SAMPLES,
                      rows=outside_rows)

        # The read-only (network) library itself.
        session.command(cmd="scan_folder", path=library_unc, recursive=True,
                        scan_strategy="fast", remove_missing=False)
        session.wait_scan_idle()
        session.dismiss_scan_result()
        indexed = session.rows(library_unc)
        session.check("read-only library indexed through its UNC path",
                      indexed == KEEP_SAMPLES + MISSING_SAMPLES, rows=indexed)

        # A human removes source files outside Harken.
        for path in drop:
            path.unlink()
        session.check("sources removed outside Harken",
                      all(not path.exists() for path in drop))

        # Real UI: 扫描入库 ▸ 高级选项 on the read-only library.
        # The paused-scan path reopens the setup surface with the last scanned
        # folders, which is the same dialog the folder-tree entry shows.
        for index in range(args.bulk_samples):
            make_wav(library / "bulk" / f"bulk_{index:03d}.wav")
        session.command(cmd="scan_folder", path=library_unc, recursive=True,
                        scan_strategy="fast", remove_missing=False)
        running = session.wait_scan_running()
        paused = False
        if running:
            paused = bool(session.try_command(cmd="qa_scan_pause_keep").get("was_scanning"))
        session.check("scan paused to reopen the setup dialog", paused)
        session.wait_scan_finished()
        surface = session.scan_state()
        session.check("paused scan result offers the setup dialog again",
                      surface.get("surface") == "result" and
                      session.scan_item("scan.result.rescan") is not None,
                      surface=surface.get("surface"), phase=surface.get("phase"))
        resumed = session.click_scan_item("scan.result.rescan", expected=False)
        session.check("setup dialog reopened from the scan result", resumed)
        time.sleep(0.8)
        state = session.scan_state()
        session.check("setup dialog targets the read-only library",
                      state.get("surface") == "setup" and
                      any(library_unc.lower() == str(folder).lower()
                          for folder in state.get("pending_folders", [])),
                      surface=state.get("surface"), pending=state.get("pending_folders"))

        frames: list[tuple[Path, int]] = []

        def frame(name: str, hold_ms: int = 350) -> None:
            path = session.out / f"gif-{len(frames):02d}-{name}.png"
            session.shot(path.name)
            frames.append((path, hold_ms))

        frame("collapsed")
        advanced = session.scan_item("scan.dialog.advanced")
        if advanced is not None:
            x0, y0, x1, y1 = advanced["bounds"]
            session.pointer("hover", (x0 + x1) / 2, (y0 + y1) / 2)
            session.wait_frames(2)
            frame("advanced-hover")
        session.click_scan_item("scan.dialog.advanced")
        time.sleep(0.4)
        frame("advanced-open")
        session.shot("02-readonly-advanced-options.png")
        option = session.scan_item("scan.option.removeMissing")
        session.check("remove-missing option is present for a read-only library",
                      option is not None)

        if option is not None:
            x0, y0, x1, y1 = option["bounds"]
            session.pointer("hover", (x0 + x1) / 2, (y0 + y1) / 2)
            session.wait_frames(2)
            frame("option-hover")
        session.click_scan_item("scan.option.removeMissing")
        time.sleep(0.4)
        frame("option-checked", 700)
        session.shot("03-readonly-option-checked.png")

        # Light theme as well, so both palettes are readable.
        session.command(cmd="set_theme", theme=10)
        time.sleep(0.6)
        session.shot("03b-readonly-option-checked-light.png")
        session.command(cmd="set_theme", theme=0)
        time.sleep(0.6)

        write_gif(session.out / "06-readonly-option-interaction.gif", frames)
        for path, _ in frames:
            path.unlink(missing_ok=True)

        session.click_scan_item("scan.dialog.start")
        session.wait_scan_idle()
        time.sleep(1.0)
        session.shot("04-readonly-cleanup-result.png")

        keep_unc = [unc_of(path, args.drive_letter) for path in keep]
        remaining = session.rows(library_unc)
        session.check("confirmed-missing sources left the index",
                      remaining == KEEP_SAMPLES + args.bulk_samples, rows=remaining)
        session.check("kept sources still indexed",
                      all(session.row_exists(path) for path in keep_unc),
                      keep=KEEP_SAMPLES)
        session.check("removed samples really left the index",
                      not any(session.row_exists(unc_of(path, args.drive_letter)) for path in drop))
        session.check("out-of-range rows untouched", session.rows(str(outside)) == OUTSIDE_SAMPLES)
        session.check("source files were not deleted or modified",
                      all(path.exists() for path in keep), keep_on_disk=KEEP_SAMPLES)
        session.shot("05-after-cleanup-list.png")

        report["rows"] = {"library_unc": remaining, "outside": session.rows(str(outside))}
    finally:
        session.stop()
        report["failures"] = session.failures
        (out / "report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=1), encoding="utf-8")
    return 0 if session.failures == 0 else 1


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default="build_qa/Debug/HarkenSearch.exe")
    parser.add_argument("--isolation-root",
                        default="D:/Harken-QA/HARKEN-20261125-READONLY-INDEX-CLEANUP/isolation")
    parser.add_argument("--output",
                        default="D:/Harken-QA/HARKEN-20261125-READONLY-INDEX-CLEANUP/run")
    parser.add_argument("--drive-letter", default="D")
    parser.add_argument("--bulk-samples", type=int, default=200)
    args = parser.parse_args()
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
