"""Run the internal Windows YAMNet smoke checks in the fixed QA profile."""

import argparse
import csv
import hashlib
import json
from pathlib import Path
import sqlite3
import threading
import time
import uuid

import psutil
import win32con
import win32event
import win32gui
import win32process

from qa_fresh_result_driver import FreshResultDriver
from qa_required_library_setup import PrivateDesktop, wait_state


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def query(database, sql):
    with sqlite3.connect(database.as_uri() + "?mode=ro", uri=True) as connection:
        return connection.execute(sql).fetchall()


def wait_for(read, predicate, label, timeout=90):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = read()
        if predicate(last):
            return last
        time.sleep(0.08)
    raise AssertionError((label, last))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("exe", "root", "audio", "output"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--foreground-probe", action="store_true")
    parser.add_argument("--exercise-partial-resume", action="store_true")
    parser.add_argument("--exercise-restart", action="store_true")
    parser.add_argument("--expect-capped", action="store_true")
    parser.add_argument("--settle-seconds", type=int, default=2, choices=range(0, 121), metavar="0..120")
    args = parser.parse_args()
    exe, root, audio, output = (getattr(args, name).resolve() for name in ("exe", "root", "audio", "output"))
    if not audio.is_relative_to(root) or not output.is_relative_to(root):
        parser.error("audio and output must be in the fixed isolation root")
    waves = sorted(path for path in audio.iterdir() if path.is_file() and path.suffix.lower() == ".wav")
    if len(waves) < 20 or any(path.resolve() != path for path in waves):
        parser.error("provide at least 20 copied WAVs without links")
    output.mkdir(parents=True, exist_ok=False)
    runtime = root / "profile/runtime"
    runtime.mkdir(parents=True, exist_ok=True)
    profile = root / "profile/Local/HarkenSearch"
    tag = uuid.uuid4().hex[:8]
    source = profile / f"Database/YamnetSource-{tag}/main.db"
    other = profile / f"Database/YamnetOther-{tag}/main.db"
    index = source.with_name(source.name + ".yamnet-qa-v1.db")
    other_index = other.with_name(other.name + ".yamnet-qa-v1.db")
    for database in (source, other):
        database.parent.mkdir(parents=True)
        with sqlite3.connect(database) as connection:
            connection.execute("PRAGMA user_version=1")
    (profile / "settings.ini").write_text(
        "viewMode=1\nshowWelcomeOnStartup=0\ncloseButtonAction=2\nsearchRealtime=1\nlanguage=0\n"
        f"currentDbPath={source}\n", encoding="utf-8")
    model = root / "qa-yamnet/yamnet.onnx"
    hashes = {path.name: digest(path) for path in waves}
    report = {
        "exe_sha256": digest(exe), "model_sha256": digest(model), "clip_count": len(waves),
        "source_db": str(source), "index_db": str(index), "checks": {},
        "driver_sha256": digest(Path(__file__)), "settle_seconds": args.settle_seconds,
    }
    checks = report["checks"]
    driver = FreshResultDriver(runtime, output)
    desktop = PrivateDesktop()
    handle = None
    identity = None
    sampler = None
    stop_sampling = threading.Event()
    phase = "baseline"

    def cmd(name, **payload):
        return driver.command({"cmd": name, **payload})

    def scan_control(action):
        return cmd("yamnet_qa", action=action)

    def status():
        return scan_control("status")

    def close_candidate(process, hwnd):
        try:
            if hwnd is not None:
                win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
            if win32event.WaitForSingleObject(process, 5000) != win32con.WAIT_OBJECT_0:
                report["forced_process_stop"] = True
                win32process.TerminateProcess(process, 1)
                win32event.WaitForSingleObject(process, 5000)
            return win32process.GetExitCodeProcess(process)
        finally:
            process.Close()

    def foreground_probe():
        observations = []
        for clip in sorted(waves, key=lambda path: path.stat().st_size, reverse=True)[:3]:
            started = time.perf_counter()
            cmd("search", query='"' + clip.stem + '"')
            wait_for(
                lambda: cmd("get_results", limit=12),
                lambda row: len(row["items"]) == 1 and Path(row["items"][0]["name"]).stem == clip.stem,
                "search found the requested clip", 12,
            )
            search_ms = round((time.perf_counter() - started) * 1000, 1)
            cmd("load_path", path=str(clip))
            wait_for(lambda: cmd("get_state"),
                     lambda row: row["audio_loaded"] and Path(row["current_file"]).resolve() == clip,
                     "clip loaded for audition", 12)
            started = time.perf_counter()
            cmd("play")
            playing = wait_for(lambda: cmd("get_state"),
                               lambda row: row["play_state"] == "playing" and row["playback_position"] > 0,
                               "audition cursor advanced", 12)
            audition_ms = round((time.perf_counter() - started) * 1000, 1)
            active = status()
            cmd("stop")
            observations.append({
                "clip": clip.name, "search_qa_round_trip_ms": search_ms,
                "audition_qa_round_trip_ms": audition_ms, "playback_position": playing["playback_position"],
                "foreground_busy": active["foreground_busy"], "scan_state": active["state"],
                "model_sessions": active["model_sessions"],
            })
        return observations

    def sample(pid):
        process = psutil.Process(pid)
        started = time.monotonic()
        with (output / "process-memory.csv").open("w", newline="", encoding="utf-8") as stream:
            writer = csv.writer(stream)
            writer.writerow(("elapsed_ms", "phase", "private_bytes", "uss_bytes", "available_ram_bytes"))
            while not stop_sampling.is_set():
                memory = process.memory_full_info()
                writer.writerow((round((time.monotonic() - started) * 1000), phase,
                                 memory.private, memory.uss, psutil.virtual_memory().available))
                stop_sampling.wait(0.25)

    try:
        handle, pid = desktop.start(exe, environment_overrides={"AURA_RUNTIME_ROOT": str(runtime)})
        identity = driver.command({"cmd": "magic_eq_identity"}, timeout=60)
        assert identity["pid"] == pid and Path(identity["exe_path"]).resolve() == exe, identity
        assert Path(identity["isolation_root"]).resolve() == root, identity
        assert Path(identity["runtime_root"]).resolve() == runtime, identity
        wait_state(driver, lambda state: state["main_ui_ready"] and state.get("db_path")
                   and Path(state["db_path"]).resolve() == source, "isolated source library", timeout=90)
        assert not status()["enabled"] and not index.exists()
        try:
            scan_control("start")
        except RuntimeError as error:
            assert error.args[0]["error"] == "action_not_available", error
        else:
            raise AssertionError("disabled scan started")
        checks["default_off"] = status()
        scan_control("enable")
        cmd("scan_folder", path=str(audio), recursive=False, update_existing=False,
            remove_missing=False, cache_waveforms=False, build_similarity_index=False, worker_threads=2)
        ingest = wait_for(lambda: cmd("scan_status"), lambda row: not row["scanning"], "product import", 450)
        assert ingest["errors"] == 0, ingest
        wait_for(lambda: cmd("wait_probe_ready"), lambda row: row["ready"], "product import settled")
        assert query(source, "SELECT COUNT(*) FROM audio_files") == [(len(waves),)]
        assert status()["model_sessions"] == 0 and not index.exists()
        checks["enabled_without_start"] = status()
        scan_control("disable")
        sampler = threading.Thread(target=sample, args=(pid,))
        sampler.start()
        if args.foreground_probe:
            checks["foreground_baseline"] = foreground_probe()
        time.sleep(2)
        phase = "scanning"
        scan_control("enable")
        scan_control("start")
        scan_control("pause")
        before_pause = wait_for(status, lambda row: row["state"] == "paused", "pause")
        time.sleep(0.8)
        after_pause = status()
        assert before_pause["indexed"] == after_pause["indexed"], (before_pause, after_pause)
        checks["pause"] = after_pause
        scan_control("resume")
        if args.foreground_probe:
            checks["foreground_scanning"] = foreground_probe()
            assert any(row["foreground_busy"] and row["model_sessions"] == 1
                       for row in checks["foreground_scanning"]), checks["foreground_scanning"]
        terminal = {"completed", "failed", "cancelled"}
        scanned = wait_for(status, lambda row: row["state"] in terminal, "analysis completed", timeout=450)
        phase = "after"
        assert scanned["state"] == "completed" and scanned["indexed"] == len(waves) \
            and scanned["model_sessions"] == 0 and scanned["failed"] == 0, scanned
        checks["analysis"] = scanned
        rows = query(index, "SELECT samples, labels, length(embedding) FROM qa_results")
        assert len(rows) == len(waves), len(rows)
        assert all(0 < frames <= 60 * 16000 and len(json.loads(labels)) == 5 and size == 4096
                   for frames, labels, size in rows), rows[:3]
        checks["index"] = {"rows": len(rows), "max_samples": max(frames for frames, _, _ in rows)}
        if args.expect_capped:
            assert checks["index"]["max_samples"] == 60 * 16000, checks["index"]
        assert query(source, "SELECT COUNT(*) FROM sqlite_master WHERE name='qa_results'") == [(0,)]
        assert query(source, "SELECT COUNT(*) FROM audio_files") == [(len(waves),)]
        time.sleep(args.settle_seconds)
        phase = "control"
        scan_control("start")
        repeated = wait_for(status, lambda row: row["state"] in terminal, "resume without duplicates")
        assert repeated["state"] == "completed" and repeated["indexed"] == 0 \
            and repeated["skipped"] == len(waves), repeated
        checks["no_duplicate"] = repeated
        scan_control("start")
        scan_control("pause")
        scan_control("cancel")
        cancelled = wait_for(status, lambda row: row["state"] == "cancelled", "cancel")
        assert cancelled["model_sessions"] == 0, cancelled
        checks["cancel"] = cancelled
        scan_control("start")
        scan_control("pause")
        scan_control("disable")
        disabled = wait_for(status, lambda row: row["state"] == "cancelled", "disable")
        assert disabled["model_sessions"] == 0 and not disabled["enabled"], disabled
        checks["disable"] = disabled
        if args.exercise_partial_resume or args.exercise_restart:
            with sqlite3.connect(source.as_uri() + "?mode=ro", uri=True) as original:
                with sqlite3.connect(other) as copy:
                    original.backup(copy)
            assert query(other, "SELECT COUNT(*) FROM audio_files") == [(len(waves),)]
        scan_control("enable")
        scan_control("start")
        scan_control("pause")
        cmd("switch_library", path=str(other))
        wait_state(driver, lambda state: state.get("db_path") and Path(state["db_path"]).resolve() == other
                   and not state["db_switch_in_progress"], "second isolated library")
        switched = wait_for(status, lambda row: row["state"] == "cancelled", "library switch")
        assert switched["model_sessions"] == 0 and not switched["enabled"] and not other_index.exists(), switched
        checks["switch"] = switched
        if args.exercise_partial_resume:
            scan_control("enable")
            scan_control("start")
            wait_for(status, lambda row: row["indexed"] >= 12 or row["state"] in terminal,
                     "second library committed its first results")
            scan_control("cancel")
            partial = wait_for(status, lambda row: row["state"] == "cancelled", "partial cancel")
            committed = query(other_index, "SELECT COUNT(*) FROM qa_results")[0][0]
            assert partial["model_sessions"] == 0 and 12 <= committed < len(waves), (partial, committed)
            assert query(index, "SELECT COUNT(*) FROM qa_results") == [(len(waves),)]
            scan_control("start")
            resumed = wait_for(status, lambda row: row["state"] in terminal, "second library resumed", timeout=450)
            assert resumed["state"] == "completed" and resumed["skipped"] == committed \
                and resumed["indexed"] + committed == len(waves) and resumed["model_sessions"] == 0, resumed
            assert query(other_index, "SELECT COUNT(*) FROM qa_results") == [(len(waves),)]
            checks["partial_resume"] = {"retained": committed, "resume": resumed}
        if args.exercise_restart:
            scan_control("enable")
            scan_control("start")
            running = wait_for(status, lambda row: row["model_sessions"] == 1 or row["state"] in terminal,
                               "active worker before shutdown")
            assert running["state"] == "running" and running["model_sessions"] == 1, running
            paused = scan_control("pause")
            assert paused["state"] == "paused" and paused["model_sessions"] == 1, paused
            stop_sampling.set()
            sampler.join()
            exiting, handle = handle, None
            closing_code = close_candidate(exiting, identity["hwnd"])
            assert closing_code == 0 and not report.get("forced_process_stop"), closing_code
            committed_before = query(other_index, "SELECT COUNT(*) FROM qa_results")[0][0] if other_index.exists() else 0
            identity = None
            handle, pid = desktop.start(exe, environment_overrides={"AURA_RUNTIME_ROOT": str(runtime)})
            identity = driver.command({"cmd": "magic_eq_identity"}, timeout=60)
            assert identity["pid"] == pid and Path(identity["exe_path"]).resolve() == exe, identity
            assert Path(identity["isolation_root"]).resolve() == root, identity
            wait_state(driver, lambda state: state["main_ui_ready"] and state.get("db_path")
                       and Path(state["db_path"]).resolve() == other, "reopened second library")
            off = status()
            assert off["state"] == "idle" and not off["enabled"] and off["model_sessions"] == 0, off
            committed_after = query(other_index, "SELECT COUNT(*) FROM qa_results")[0][0] if other_index.exists() else 0
            assert committed_before == committed_after, (committed_before, committed_after)
            checks["restart"] = {"closed_with_paused_model": paused["model_sessions"],
                                 "shutdown_exit": closing_code, "reopened": off, "retained": committed_after}
        checks["source_files_unchanged"] = all(hashes[path.name] == digest(path) for path in waves)
        assert checks["source_files_unchanged"]
    except BaseException as error:
        report["error"] = repr(error)
        raise
    finally:
        stop_sampling.set()
        if sampler is not None:
            sampler.join()
        if handle is not None:
            hwnd = identity["hwnd"] if identity is not None and identity.get("pid") == pid else None
            report["process_exit"] = close_candidate(handle, hwnd)
        desktop.close()
        (output / "receipt.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
