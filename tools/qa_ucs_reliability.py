"""UCS subcategory reliability checks on synthetic copies inside the isolated root.

Three modes share one entry point so the proof stays reproducible:

  migrate    build a legacy-shaped copy (no UCS column/index/triggers), open it with
             the app so the primary-connection migration runs, then verify the
             derived index and record sha256/size/mtime of every database file.
  interrupt  start a real scan of synthetic WAVs, hard-kill the process mid-scan,
             reopen the same library and verify the index is rebuilt and consistent.
  perf       measure the synchronous facet getter's data-layer latency cold (fresh process)
             and hot (one process), then report p95. The real sidebar first-screen path is
             measured by the normal-build UI probe, not by this isolated getter probe.

The script only touches files under --isolation-root and --output.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import statistics
import subprocess
import sys
import time
import uuid
import wave

from qa_folder_shortcuts import Driver

WS = b" \t\r\n\f\v"


def normalize(value):
    raw = (value or "").encode("utf-8").strip(WS)
    return bytes(c - 32 if 97 <= c <= 122 else c for c in raw).decode("utf-8")


def split_values(value):
    seen, out = set(), []
    for token in (value or "").split(","):
        normalized = normalize(token)
        if normalized and normalized not in seen:
            seen.add(normalized)
            out.append(normalized)
    return out


def natural_key(value):
    """Approximation of the app's AURA_NATURAL collation: digits compare numerically."""
    import re
    return [int(part) if part.isdigit() else part.lower() for part in re.split(r"(\d+)", value or "")]


def open_db(path, readonly=True):
    # The schema carries an index using the app's AURA_NATURAL collation.
    db = sqlite3.connect(f"file:{path}?mode=ro", uri=True) if readonly else sqlite3.connect(path)
    db.create_collation("AURA_NATURAL", lambda a, b: (natural_key(a) > natural_key(b)) - (natural_key(a) < natural_key(b)))
    return db


def expected_index_rows(db_path):
    db = open_db(db_path)
    try:
        rows = db.execute("SELECT COALESCE(subcategory,''), COALESCE(user_subcategory,'') FROM audio_files")
        return sum(len(split_values(vendor)) + len(split_values(user)) for vendor, user in rows)
    finally:
        db.close()


def file_state(path):
    stat = path.stat()
    return {
        "path": str(path),
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "size": stat.st_size,
        "mtime": int(stat.st_mtime),
    }


def bundle_state(directory):
    # Include the WAL sidecars: the app commits into them, so main.db bytes alone can look unchanged.
    return [file_state(p) for p in sorted(directory.glob("main.db*")) if p.is_file()]


def make_legacy_copy(base_db, target_dir):
    """Recreate the pre-card shape: no user_subcategory column, no derived index."""
    target_dir.mkdir(parents=True, exist_ok=True)
    for source in sorted(base_db.parent.glob("main*.db")):
        shutil.copy2(source, target_dir / source.name)
    db = open_db(target_dir / "main.db", readonly=False)
    try:
        triggers = [row[0] for row in db.execute(
            "SELECT name FROM sqlite_master WHERE type='trigger' AND name LIKE 'trg_subcategory_index_%'")]
        for name in triggers:
            db.execute(f"DROP TRIGGER {name}")
        db.execute("DROP TABLE IF EXISTS subcategory_index")
        columns = {row[1] for row in db.execute("PRAGMA table_info(audio_files)")}
        if "user_subcategory" in columns:
            db.execute("ALTER TABLE audio_files DROP COLUMN user_subcategory")
        db.execute("DELETE FROM app_meta WHERE key IN "
                   "('subcategory_index_version','subcategory_normalizer_version','subcategory_index_dirty')")
        db.commit()
        remaining = {row[1] for row in db.execute("PRAGMA table_info(audio_files)")}
        assert "user_subcategory" not in remaining
        assert db.execute("SELECT COUNT(*) FROM sqlite_master WHERE name='subcategory_index'").fetchone()[0] == 0
    finally:
        db.close()


def write_settings(root, library):
    settings = root / "profile/Local/HarkenSearch/settings.ini"
    settings.parent.mkdir(parents=True, exist_ok=True)
    settings.write_text("\n".join([
        "viewMode=1", "activeSidebarSection=2", "showWelcomeOnStartup=0", "closeButtonAction=2",
        f"currentDbPath={library}", "recentDbCount=1", f"recentDb0={library}", "",
    ]), encoding="utf-8")


def launch(exe, root, output):
    import win32con

    runtime = root / "profile/runtime"
    runtime.mkdir(parents=True, exist_ok=True)
    driver = Driver(runtime, output)
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = win32con.SW_SHOWNOACTIVATE
    env = dict(os.environ, AURA_HARNESS_MULTI_INSTANCE="1", AURA_HARNESS_LANE_KIND="folder-search",
               AURA_DISABLE_SINGLE_INSTANCE="1", AURA_RUNTIME_ROOT=str(runtime))
    process = subprocess.Popen([str(exe)], cwd=str(exe.parent), env=env, startupinfo=startup,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    hwnd = driver.command({"cmd": "magic_eq_identity"}, timeout=60)["hwnd"]
    return process, driver, hwnd


def wait_ready(driver, timeout=90):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        state = driver.command({"cmd": "get_state"})
        if state.get("main_ui_ready") and state.get("total_count", 0) > 0:
            return state
        time.sleep(0.2)
    raise TimeoutError("library did not become ready")


def close(process, hwnd):
    """Close the real window so SQLite checkpoints; fall back to a hard kill."""
    import win32con
    import win32gui

    if process.poll() is not None:
        return
    if hwnd and win32gui.IsWindow(hwnd):
        win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
    try:
        process.wait(timeout=20)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=10)


def reload_index_state(db_path):
    db = open_db(db_path)
    try:
        meta = dict(db.execute("SELECT key, value FROM app_meta WHERE key LIKE 'subcategory_%'"))
        rows = db.execute("SELECT COUNT(*) FROM subcategory_index").fetchone()[0]
        columns = {row[1] for row in db.execute("PRAGMA table_info(audio_files)")}
        files = db.execute("SELECT COUNT(*) FROM audio_files").fetchone()[0]
        return {"meta": meta, "index_rows": rows, "files": files,
                "has_column": "user_subcategory" in columns}
    finally:
        db.close()


def run_migrate(args):
    root, output, base = args.isolation_root.resolve(), args.output.resolve(), args.base_db.resolve()
    output.mkdir(parents=True, exist_ok=True)
    legacy = root / "legacy"
    if legacy.exists():
        raise RuntimeError("use a fresh isolation root; legacy copy already exists")
    make_legacy_copy(base, legacy)
    library = legacy / "main.db"
    write_settings(root, library)
    before = bundle_state(legacy)
    process, driver, hwnd = launch(args.exe.resolve(), root, output)
    try:
        wait_ready(driver)
    finally:
        close(process, hwnd)
    after = bundle_state(legacy)
    state = reload_index_state(library)
    expected = expected_index_rows(library)
    report = {
        "mode": "migrate",
        "library": str(library),
        "files_before": before,
        "files_after": after,
        "index_rows": state["index_rows"],
        "expected_rows": expected,
        "has_column": state["has_column"],
        "meta": state["meta"],
        "rows_match": state["index_rows"] == expected,
        "clean": state["meta"].get("subcategory_index_dirty") == "0"
                 and state["meta"].get("subcategory_index_version") == "1"
                 and state["meta"].get("subcategory_normalizer_version") == "1",
    }
    (output / "migrate.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    assert report["has_column"] and report["rows_match"] and report["clean"], report
    print("PASS: legacy copy migrated in place; index rows match raw values; hashes and times recorded")


def synth_wav(path):
    if path.exists():
        return
    with wave.open(str(path), "wb") as audio:
        audio.setparams((2, 2, 48000, 0, "NONE", "not compressed"))
        audio.writeframes(bytes(48000 * 4 * 4))


def run_interrupt(args):
    root, output, base = args.isolation_root.resolve(), args.output.resolve(), args.base_db.resolve()
    output.mkdir(parents=True, exist_ok=True)
    library_dir = root / "run"
    if library_dir.exists():
        raise RuntimeError("use a fresh isolation root; run copy already exists")
    library_dir.mkdir(parents=True, exist_ok=True)
    for source in sorted(base.parent.glob("main*.db")):
        shutil.copy2(source, library_dir / source.name)
    wav_dir = root / "wavs"
    wav_dir.mkdir(parents=True, exist_ok=True)
    for index in range(args.wav_count):
        synth_wav(wav_dir / f"int-{index:04d}.wav")
    library = library_dir / "main.db"
    write_settings(root, library)
    process, driver, hwnd = launch(args.exe.resolve(), root, output)
    began = None
    try:
        wait_ready(driver)
        before = driver.command({"cmd": "get_state"})["total_count"]
        began = driver.command({"cmd": "start_scan", "path": str(wav_dir), "recursive": True,
                                "update_existing": True, "remove_missing": False})
        assert began.get("ok") and began.get("started"), began
        # Kill only after the ingest has committed some rows, so the interruption is real.
        deadline = time.monotonic() + 60
        progress = driver.command({"cmd": "scan_status"})
        while progress.get("added", 0) < args.kill_after_added and time.monotonic() < deadline:
            time.sleep(0.1)
            progress = driver.command({"cmd": "scan_status"})
        if progress.get("added", 0) < args.kill_after_added:
            raise RuntimeError("scan did not commit enough rows before the kill deadline; interruption not exercised")
        if not progress.get("scanning"):
            raise RuntimeError("scan was no longer running at the kill point; interruption not exercised")
        time.sleep(args.kill_after)
    finally:
        process.kill()
        process.wait(timeout=20)
    interrupted = reload_index_state(library)
    process, driver, hwnd = launch(args.exe.resolve(), root, output)
    try:
        after_state = wait_ready(driver)
    finally:
        close(process, hwnd)
    recovered = reload_index_state(library)
    expected = expected_index_rows(library)
    # Second scenario: a rebuild that died halfway leaves dirty=1 plus a partial table.
    # Opening the library must rebuild it rather than serving the partial index.
    db = open_db(library, readonly=False)
    try:
        db.execute("INSERT INTO app_meta(key, value) VALUES('subcategory_index_dirty','1') "
                   "ON CONFLICT(key) DO UPDATE SET value='1'")
        db.execute("DELETE FROM subcategory_index WHERE rowid % 3 = 0")
        db.commit()
    finally:
        db.close()
    partial = reload_index_state(library)
    process, driver, hwnd = launch(args.exe.resolve(), root, output)
    try:
        wait_ready(driver)
    finally:
        close(process, hwnd)
    repaired = reload_index_state(library)

    report = {
        "mode": "interrupt",
        "library": str(library),
        "files_before_scan": before,
        "scan_started": began,
        "progress_at_kill": {k: progress.get(k) for k in ("scanning", "added", "skipped", "total", "progress")},
        "interrupted": interrupted,
        "files_after_restart": after_state["total_count"],
        "recovered": recovered,
        "expected_rows": expected,
        "rows_match": recovered["index_rows"] == expected,
        "clean": recovered["meta"].get("subcategory_index_dirty") == "0",
        "partial_before_repair": partial,
        "repaired": repaired,
        "repaired_clean": repaired["meta"].get("subcategory_index_dirty") == "0"
                          and repaired["index_rows"] == expected,
    }
    (output / "interrupt.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    assert report["rows_match"] and report["clean"], report
    assert interrupted["files"] >= before, "the kill lost the ingested rows"
    assert report["repaired_clean"], report
    print("PASS: killed mid-scan; restart kept a consistent index and repaired a half-built rebuild")


def percentile(values, fraction):
    ordered = sorted(values)
    index = max(0, min(len(ordered) - 1, int(round(fraction * (len(ordered) - 1)))))
    return ordered[index]


def run_perf(args):
    root, output, base = args.isolation_root.resolve(), args.output.resolve(), args.base_db.resolve()
    output.mkdir(parents=True, exist_ok=True)
    library_dir = root / "perf"
    if library_dir.exists():
        raise RuntimeError("use a fresh isolation root; perf copy already exists")
    library_dir.mkdir(parents=True, exist_ok=True)
    for source in sorted(base.parent.glob("main*.db")):
        shutil.copy2(source, library_dir / source.name)
    library = library_dir / "main.db"
    write_settings(root, library)

    cold = []
    for _ in range(args.samples):
        process, driver, hwnd = launch(args.exe.resolve(), root, output)
        try:
            wait_ready(driver)
            started = time.perf_counter()
            driver.command({"cmd": "ucs_subcategory", "action": "state"})
            cold.append((time.perf_counter() - started) * 1000.0)
        finally:
            close(process, hwnd)

    process, driver, hwnd = launch(args.exe.resolve(), root, output)
    hot = []
    try:
        wait_ready(driver)
        for index in range(args.samples):
            driver.command({"cmd": "ucs_subcategory", "action": "state"})
            started = time.perf_counter()
            if index % 2:
                driver.command({"cmd": "ucs_subcategory", "action": "filter", "prefix": "F"})
            else:
                driver.command({"cmd": "ucs_subcategory", "action": "filter"})
            hot.append((time.perf_counter() - started) * 1000.0)
    finally:
        close(process, hwnd)

    report = {
        "mode": "perf",
        "path": "sync_getter_data_layer",
        "samples": args.samples,
        "cold_ms": cold,
        "hot_ms": hot,
        "cold_p50": statistics.median(cold),
        "cold_p95": percentile(cold, 0.95),
        "hot_p50": statistics.median(hot),
        "hot_p95": percentile(hot, 0.95),
        "budget_ms": 1800,
    }
    (output / "perf.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    assert report["cold_p95"] <= report["budget_ms"] and report["hot_p95"] <= report["budget_ms"], report
    print(f"PASS: sync getter cold p95 {report['cold_p95']:.1f} ms, hot p95 {report['hot_p95']:.1f} ms "
          f"over {args.samples} samples each (budget 1800 ms)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("migrate", "interrupt", "perf"))
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--base-db", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--wav-count", type=int, default=400)
    parser.add_argument("--kill-after", type=float, default=0.4)
    parser.add_argument("--kill-after-added", type=int, default=20)
    parser.add_argument("--samples", type=int, default=20)
    namespace = parser.parse_args()
    try:
        {"migrate": run_migrate, "interrupt": run_interrupt, "perf": run_perf}[namespace.mode](namespace)
    except Exception as error:  # noqa: BLE001 - the script reports the raw failure
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
