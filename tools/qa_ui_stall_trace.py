"""Exercise the UI stall trace (UiStallMs / UiStallOutsideFrameMs / UiStallPhase).

The trace is diagnostics-only: it names the frame phase that held the UI thread
for 100 ms or more, and the support bundle now exports that phase name instead of
dropping it as free text. This QA script proves both ends against one real EXE:

1. With diagnostics on and the app idle, an export contains no stall rows, so
   deliberate frame pacing is not reported as a freeze.
2. A QA-only probe blocks the UI thread 300 ms inside the "QaStallProbe" phase.
   The next export names that phase and its duration.
3. Minimizing and restoring the window is not reported as a stall: the frame
   delta contains unseen wall time, not UI-thread work.

Requires pywin32. Everything runs on a private desktop; no input reaches the
user's desktop, and the profile stays inside --isolation-root.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import sys
import time
import zipfile

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

STALL_THRESHOLD_MS = 100
PROBE_MS = 300
MIN_PROBE_MS = 100
MAX_PROBE_MS = 2000
MAX_EXPORT_WAIT_S = 30


def effective_probe_ms(requested: int) -> int:
    """The app clamps the probe to its accepted window; checks must use that value.

    A requested 5000 ms becomes a 2000 ms probe. Comparing the exported stall
    against 80% of the requested value would fail on a correct export.
    """
    return max(MIN_PROBE_MS, min(MAX_PROBE_MS, int(requested)))


def acquire_export(driver, export_dir: Path, before: set[Path], label: str) -> Path:
    """Ask for one support bundle and return the ZIP it published."""
    reply = driver.command({"cmd": "diagnostic_export"}, timeout=30)
    if not reply.get("started"):
        raise AssertionError(f"{label}: export did not start: {reply}")
    deadline = time.monotonic() + MAX_EXPORT_WAIT_S
    while time.monotonic() < deadline:
        current = {path for path in export_dir.glob("*.zip") if path.is_file()}
        fresh = sorted(current - before, key=lambda path: path.stat().st_mtime)
        if fresh:
            # File appears before the writer closes it; retry until it opens.
            try:
                with zipfile.ZipFile(fresh[-1]) as archive:
                    if "manifest.json" in archive.namelist():
                        before.add(fresh[-1])
                        return fresh[-1]
            except (OSError, zipfile.BadZipFile):
                pass
        time.sleep(0.2)
    raise AssertionError(f"{label}: no bundle appeared in {export_dir}")


def read_logs(path: Path) -> list[dict]:
    with zipfile.ZipFile(path) as archive:
        return json.loads(archive.read("logs.json").decode("utf-8"))


def main() -> int:
    import win32con
    import win32event
    import win32gui
    import win32process
    from qa_required_library_setup import PrivateDesktop, wait_state
    from qa_transport_themes import Driver

    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--isolation-root", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--probe-ms", type=int, default=PROBE_MS)
    args = parser.parse_args()
    probe_ms = effective_probe_ms(args.probe_ms)

    exe = Path(args.exe).resolve()
    root = Path(args.isolation_root).resolve()
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=False)
    runtime = root / "profile" / "runtime"
    runtime.mkdir(parents=True, exist_ok=True)
    export_dir = root / "profile" / "Local" / "HarkenSearch" / "diagnostic-exports"
    export_dir.mkdir(parents=True, exist_ok=True)

    report: dict = {
        "exe": str(exe),
        "exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "started_at": datetime.now(timezone.utc).isoformat(),
        "requested_probe_ms": args.probe_ms,
        "probe_ms": probe_ms,
        "checks": [],
    }
    failures: list[str] = []

    def check(name: str, passed: bool, detail: dict) -> None:
        report["checks"].append({"name": name, "passed": bool(passed), **detail})
        print(("PASS: " if passed else "FAIL: ") + name, flush=True)
        if not passed:
            failures.append(name)

    desktop = PrivateDesktop()
    process = None
    driver = Driver(runtime, out)
    seen_exports = set(export_dir.glob("*.zip"))
    try:
        process, pid = desktop.start(exe)
        identity = driver.command({"cmd": "magic_eq_identity"}, timeout=90)
        assert identity["pid"] == pid and Path(identity["exe_path"]).resolve() == exe, identity
        assert Path(identity["isolation_root"]).resolve() == root, identity
        report["identity"] = identity
        state = wait_state(driver, lambda s: s["main_ui_ready"], "main UI", timeout=90)
        assert state["db_path"], "the script needs a prepared isolated library"
        assert not state["new_db_dialog_open"], "the script must not create a library"

        enabled = driver.command({"cmd": "diagnostic_mode", "enabled": True}, timeout=30)
        assert enabled.get("ok"), enabled
        # Let the logger switch on and the foreground-idle pacing settle.
        time.sleep(5.0)

        idle_bundle = acquire_export(driver, export_dir, seen_exports, "idle export")
        idle_logs = read_logs(idle_bundle)
        idle_stalls = [row for row in idle_logs
                       if row.get("event") in ("UiStallMs", "UiStallPhase", "UiStallOutsideFrameMs")]
        check("idle pacing is not reported as a stall",
              not idle_stalls and idle_logs,
              {"rows": len(idle_logs), "stall_rows": idle_stalls[:4], "bundle": str(idle_bundle)})

        # Minimize for two seconds, then restore: the restore interval carries
        # the hidden wall time and must not be exported as UiStallMs.
        win32gui.ShowWindow(identity["hwnd"], win32con.SW_MINIMIZE)
        time.sleep(2.0)
        win32gui.ShowWindow(identity["hwnd"], win32con.SW_SHOW)
        win32gui.ShowWindow(identity["hwnd"], win32con.SW_RESTORE)
        driver.command({"cmd": "focus_window"}, timeout=30)
        time.sleep(1.5)
        assert win32gui.IsWindowVisible(identity["hwnd"]), "the window did not come back"
        restore_bundle = acquire_export(driver, export_dir, seen_exports, "restore export")
        restore_logs = read_logs(restore_bundle)
        restore_stalls = [row for row in restore_logs
                          if row.get("event") in ("UiStallMs", "UiStallOutsideFrameMs")]
        check("minimize then restore is not reported as a stall",
              not restore_stalls,
              {"rows": len(restore_logs), "stall_rows": restore_stalls[:4],
               "bundle": str(restore_bundle)})

        probe = driver.command({"cmd": "stall_trace_probe", "ms": args.probe_ms}, timeout=30)
        assert probe.get("ok") and probe.get("ms") == probe_ms, probe
        # The probe blocks the UI thread for probe_ms; the stall is reported by
        # the following frame. Wait for both before asking for the export.
        time.sleep(probe_ms / 1000.0 + 1.5)

        probe_bundle = acquire_export(driver, export_dir, seen_exports, "probe export")
        probe_logs = read_logs(probe_bundle)
        stall_rows = [row for row in probe_logs if row.get("event") == "UiStallMs"]
        phase_rows = [row for row in probe_logs if row.get("event") == "UiStallPhase"]
        outside_rows = [row for row in probe_logs if row.get("event") == "UiStallOutsideFrameMs"]
        worst_stall = max((float(row.get("value", 0)) for row in stall_rows), default=0.0)
        probe_phase = [row for row in phase_rows if row.get("phase") == "QaStallProbe"]
        worst_phase = max((float(row.get("duration_ms", 0)) for row in probe_phase), default=0.0)
        report["probe_bundle"] = str(probe_bundle)
        report["probe_stall_rows"] = stall_rows
        report["probe_phase_rows"] = phase_rows
        report["probe_outside_rows"] = outside_rows

        check("a >100 ms UI stall is reported",
              worst_stall >= probe_ms * 0.8,
              {"UiStallMs": worst_stall, "threshold": STALL_THRESHOLD_MS, "probe_ms": probe_ms})
        check("the stall names the phase that held the UI thread",
              worst_phase >= probe_ms * 0.8,
              {"phase": "QaStallProbe", "duration_ms": worst_phase, "probe_ms": probe_ms})
        check("stall rows carry no free-form detail",
              all("detail" not in row for row in stall_rows + phase_rows + outside_rows),
              {"keys": sorted({key for row in phase_rows for key in row})})
        check("the named phase is the only phase in that stall",
              all(row.get("phase") == "QaStallProbe" for row in phase_rows),
              {"phases": sorted({row.get("phase") for row in phase_rows})})

        driver.command({"cmd": "diagnostic_mode", "enabled": False}, timeout=30)
        driver.command({"cmd": "info_edit_input", "action": "tray_exit"}, timeout=30)
        assert win32event.WaitForSingleObject(process, 30000) == win32con.WAIT_OBJECT_0, "app did not exit"
        assert win32process.GetExitCodeProcess(process) == 0, "app failed during exit"
        process.Close()
        process = None
    finally:
        if process is not None:
            if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
                win32process.TerminateProcess(process, 1)
            process.Close()
        desktop.close()

    report["finished_at"] = datetime.now(timezone.utc).isoformat()
    report["passed"] = not failures
    (out / "stall-trace-report.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=1), encoding="utf-8")
    if failures:
        print("FAILED: " + ", ".join(failures))
        return 1
    print("PASS: UI stall trace names the blocking phase and stays quiet while idle")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
