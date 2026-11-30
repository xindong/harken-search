"""Closeout re-verification for BUG-20261124-STOP-RESUME.

Real playback through the isolated package on a private desktop:

1. play, let the position climb;
2. press stop while the fade is in flight;
3. the cursor must land on 0 and stay there -- the old bug resumed from the
   previous position once the fade was cleared;
4. play again right after the stop: it must start from 0, not from the old spot.

Nothing is reported as passing unless the running app reported it.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import struct
import time
import wave
from datetime import datetime, timezone
from pathlib import Path

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver


def write_tone(path: Path, seconds: float = 8.0, rate: int = 48000) -> None:
    frames = int(seconds * rate)
    with wave.open(str(path), "wb") as handle:
        handle.setnchannels(1)
        handle.setsampwidth(2)
        handle.setframerate(rate)
        data = bytearray()
        for index in range(frames):
            value = int(12000 * math.sin(2 * math.pi * 220.0 * index / rate))
            data += struct.pack("<h", value)
        handle.writeframes(bytes(data))


def stop_stale_instances(exe: Path, root: Path) -> None:
    """Leave no older isolated instance behind: they would answer for this root."""
    import win32api
    import win32con
    import win32process
    target = str(exe).lower()
    for pid in win32process.EnumProcesses():
        try:
            handle = win32api.OpenProcess(win32con.PROCESS_QUERY_INFORMATION | win32con.PROCESS_TERMINATE,
                                          False, pid)
        except Exception:
            continue
        try:
            path = win32process.GetModuleFileNameEx(handle, 0)
            if path.lower() == target:
                win32process.TerminateProcess(handle, 1)
        except Exception:
            pass
        finally:
            win32api.CloseHandle(handle)
    (root / "profile/runtime/qa_cmd.json").unlink(missing_ok=True)


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    exe, root, out = Path(args.exe).resolve(), Path(args.root).resolve(), Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)
    (root / "profile/runtime").mkdir(parents=True, exist_ok=True)
    fixtures = root / "fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    tone = fixtures / "StopResumeProbe.wav"
    if not tone.is_file():
        write_tone(tone)

    stop_stale_instances(exe, root)
    report = {
        "exe": str(exe),
        "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "started_at": utc_now(),
        "checks": [],
    }
    driver = Driver(root / "profile/runtime", out)
    desktop = PrivateDesktop()

    def cmd(**payload):
        return driver.command(payload)

    def check(name, ok, **details):
        report["checks"].append(dict(case=name, ok=bool(ok), **details))
        print(("PASS " if ok else "FAIL ") + name, flush=True)
        if not ok:
            raise AssertionError(f"{name}: {json.dumps(details, ensure_ascii=False)[:600]}")

    process = pid = None
    try:
        process, pid = desktop.start(exe)
        wait_state(driver, lambda s: s.get("main_ui_ready"), "main UI", timeout=90)
        state = cmd(cmd="get_state")
        if not state.get("db_path"):
            cmd(cmd="info_edit_input", action="new_db_name", text="StopResumeCloseout")
            time.sleep(0.2)
            cmd(cmd="info_edit_input", action="new_db_create")
            wait_state(driver, lambda s: bool(s.get("db_path")) and not s.get("new_db_dialog_open"),
                       "isolated library", timeout=60)

        cmd(cmd="load_path", path=str(tone))
        wait_state(driver, lambda s: s.get("audio_loaded"), "tone loaded", timeout=30)
        check("the isolated package really loaded the probing tone",
              cmd(cmd="get_state").get("audio_loaded") is True)

        # ---- 1. stop while playing: cursor must land on 0 and stay there ----
        cmd(cmd="play")
        wait_state(driver, lambda s: s.get("play_state") == "playing" and s.get("playback_position", 0) >= 0.8,
                   "playback reached 0.8 s", timeout=30)
        before = cmd(cmd="get_state")["playback_position"]
        cmd(cmd="stop")
        # Record the whole window instead of asserting mid-fade: the old build
        # zeroed the cursor, cancelled the scheduled stop and kept sounding,
        # the fixed build holds the position and only zeroes after the backend
        # stopped.
        samples = []
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            current = cmd(cmd="get_state")
            samples.append({"position": round(current.get("playback_position", -1), 3),
                            "play_state": current.get("play_state")})
            time.sleep(0.05)
        report["samples"] = samples
        report["position_before_stop"] = round(before, 3)
        final = samples[-1]
        still_sounding = [s for s in samples
                          if s["play_state"] == "playing" and s["position"] > 0.05]
        check("after stop the cursor ends at 0", abs(final["position"]) < 0.01,
              final=final, position_before=round(before, 3))
        check("nothing keeps sounding from a replayed position after the stop",
              not still_sounding, frames=len(samples), sounding=still_sounding[:4])

        capture(driver, out / "01-after-stop.png")
        report["screenshots"] = ["01-after-stop.png"]

        # ---- 2. play again right after the stop: must start at 0 ----
        cmd(cmd="play")
        started = wait_state(driver, lambda s: s.get("play_state") == "playing", "playback restarted", timeout=10)
        first = cmd(cmd="get_state")["playback_position"]
        check("the restart starts from 0 instead of the old position",
              first < max(0.35, before - 0.4), restart_position=round(first, 3), old_position=round(before, 3))
        check("the restart really plays", started.get("play_state") == "playing")

        report["passed"] = True
    except Exception as error:  # keep the real failure in the record
        report["passed"] = False
        report["error"] = str(error)
        try:
            capture(driver, out / "failure.png")
        except Exception:
            pass
    finally:
        try:
            cmd(cmd="stop")
        except Exception:
            pass
        try:
            desktop.close()
        except Exception:
            pass
        report["finished_at"] = utc_now()
        (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=1), encoding="utf-8")
        print(json.dumps({"passed": report.get("passed"), "checks": len(report["checks"]),
                          "error": report.get("error")}, ensure_ascii=False))
    return 0 if report.get("passed") else 1


if __name__ == "__main__":
    raise SystemExit(main())
