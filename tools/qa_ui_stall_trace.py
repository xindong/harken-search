"""Exercise the UI stall trace (UiStallMs / UiStallOutsideFrameMs / UiStallPhase).

The trace is diagnostics-only: it names the frame phase that held the UI thread
for 100 ms or more, and the support bundle now exports that phase name instead of
dropping it as free text. This QA script proves both ends against one real EXE:

1. With diagnostics on and the app idle, an export contains no stall rows, so
   deliberate frame pacing is not reported as a freeze.
2. A QA-only probe blocks the UI thread 300 ms inside the "QaStallProbe" phase.
   The next export names that phase and its duration.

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
import win32con
import win32event
import win32process
import zipfile

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from qa_required_library_setup import PrivateDesktop, wait_state  # noqa: E402
from qa_transport_themes import Driver  # noqa: E402

STALL_THRESHOLD_MS = 100
PROBE_MS = 300
MAX_EXPORT_WAIT_S = 30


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
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--isolation-root", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--probe-ms", type=int, default=PROBE_MS)
    args = parser.parse_args()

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
        "probe_ms": args.probe_ms,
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

        probe = driver.command({"cmd": "stall_trace_probe", "ms": args.probe_ms}, timeout=30)
        assert probe.get("ok") and probe.get("ms") == max(STALL_THRESHOLD_MS, min(2000, args.probe_ms)), probe
        time.sleep(2.0)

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
              worst_stall >= args.probe_ms * 0.8,
              {"UiStallMs": worst_stall, "threshold": STALL_THRESHOLD_MS})
        check("the stall names the phase that held the UI thread",
              worst_phase >= args.probe_ms * 0.8,
              {"phase": "QaStallProbe", "duration_ms": worst_phase})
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
