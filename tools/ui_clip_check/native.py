"""One native Harken instance per configuration, with a disposable, local database."""
from __future__ import annotations

from contextlib import closing
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import time
import wave

LANG = {"zh": 0, "en": 1, "ja": 2}
TIMEOUT_SECONDS = 180


def settings(home):
    if sys.platform == "darwin":
        return home / "Library/Application Support/ArisAudio"
    return home / "Local/HarkenSearch"


def configuration(build):
    """Refuse a normal shipping build, including a stale binary in a configured tree."""
    build = build.resolve()
    cache = dict(line.split("=", 1) for line in (build / "CMakeCache.txt").read_text(
        encoding="utf-8").splitlines() if "=" in line and not line.startswith(("//", "#")))
    if cache.get("HARKEN_UI_CLIP_CHECK:BOOL") != "ON":
        raise ValueError("Build with -DHARKEN_UI_CLIP_CHECK=ON first")
    root = None
    if sys.platform == "darwin":
        exe = build / "HarkenSearch.app/Contents/MacOS/HarkenSearch"
    elif sys.platform == "win32":
        if cache.get("ARIS_PREVIEW_ISOLATION:BOOL") != "ON" or cache.get("ARIS_PORTABLE_PREVIEW:BOOL") == "ON":
            raise ValueError("Windows requires a dedicated, pinned ARIS_PREVIEW_ISOLATION_ROOT")
        root = Path(cache["ARIS_PREVIEW_ISOLATION_ROOT:PATH"])
        if not root.is_absolute():
            raise ValueError("Use an absolute preview isolation root")
        root = root.resolve()
        if root == root.parent or (root / "profile").exists():
            raise ValueError("The preview profile must be unused")
        exe = build / "HarkenSearch.exe"
        if not exe.exists():
            exe = build / "Debug/HarkenSearch.exe"
    else:
        raise OSError("Only macOS and Windows have native recorders")
    binary = exe.read_bytes()
    if b"clip-check.request" not in binary:
        raise ValueError("The selected binary does not contain the UI recorder")
    if root:
        pinned = Path(cache["ARIS_PREVIEW_ISOLATION_ROOT:PATH"]).as_posix().encode("utf-8")
        if pinned + b"\0" not in binary or (exe.parent / "dev_mode.txt").exists():
            raise ValueError("Stale preview root or a developer profile next to the executable")
    return exe, root


def launch(exe, home, mode, log):
    overrides = dict(HARKEN_UI_CLIP_MODE=mode, HARKEN_TEST_NO_USER_STATE="1",
                     HARKEN_STARTUP_PROGRESS_PROBE="1")
    if sys.platform == "darwin":
        tmp = home / "tmp"
        tmp.mkdir()
        env = {k: v for k, v in os.environ.items() if not k.startswith(("HARKEN_", "ARIS_", "AURA_"))}
        env.update(overrides, HOME=str(home), CFFIXED_USER_HOME=str(home),
                   CFIXED_USER_HOME=str(home), TMPDIR=str(tmp) + "/")
        with log.open("wb") as out, subprocess.Popen([exe], cwd=home, env=env,
                                                      stdout=out, stderr=subprocess.STDOUT) as proc:
            try:
                return proc.wait(timeout=TIMEOUT_SECONDS)
            except subprocess.TimeoutExpired:
                proc.kill()
                raise
    # Reuse the repository's private WinSta0 desktop, never SwitchDesktop or global input.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from qa_required_library_setup import PrivateDesktop
    import win32event
    import win32process
    desk = PrivateDesktop()
    try:
        overrides.update(LOCALAPPDATA=str(home / "Local"), APPDATA=str(home / "Roaming"))
        handle, pid = desk.start(exe, environment_overrides=overrides)
        try:
            log.write_text(f"Private desktop {desk.name}, pid={pid}\n", encoding="utf-8")
            if win32event.WaitForSingleObject(handle, TIMEOUT_SECONDS * 1000) != 0:
                win32process.TerminateProcess(handle, 124)
                raise TimeoutError(f"Private desktop process {pid} exceeded {TIMEOUT_SECONDS} s")
            return win32process.GetExitCodeProcess(handle)
        finally:
            handle.Close()
    finally:
        desk.close()


def seed(out, db):
    """Start from a schema initialized by this exact app, never a user database."""
    with closing(sqlite3.connect(db)) as conn:
        conn.create_collation("AURA_NATURAL", lambda a, b: (a > b) - (a < b))
        # These fixtures have no category tokens. Refuse to emulate the app's
        # UCS normalization for any non-empty input.
        def empty_token(value):
            if value:
                raise ValueError("Unexpected UCS token in a blank fixture")
            return ""
        conn.create_function("aura_ucs_normalize", 1, empty_token)
        if conn.execute("SELECT COUNT(*) FROM audio_files").fetchone() != (0,):
            raise ValueError("Bootstrap database is not empty")
        for name in ("01.wav", "02.wav", "03.wav"):
            wav = out / name
            with wave.open(str(wav), "wb") as sound:
                sound.setparams((1, 2, 48000, 0, "NONE", ""))
                sound.writeframes(b"\x00\x00" * 48000)
            conn.execute("""INSERT INTO audio_files
                (file_name, file_path, folder_path, extension, file_size, sample_rate,
                 bit_depth, channels, total_frames, duration, format)
                VALUES (?, ?, ?, 'wav', ?, 48000, 16, 1, 48000, 1, 'WAV')""",
                         (name, str(wav), str(out), wav.stat().st_size))
        conn.commit()
        with closing(sqlite3.connect(out / "fixture.db")) as fixture:
            conn.backup(fixture)


def capture(exe, root, out, scale, mode, language):
    key = f"{scale}-{mode}-{language}"
    folder = out / key
    folder.mkdir()
    home = root / "profile" if root else folder / "profile"
    home.mkdir()
    cfg = settings(home)
    db = cfg / "Database/clip-check.db"
    db.parent.mkdir(parents=True)
    if mode == "bootstrap":
        # sqlite3's transaction context alone leaves an open handle on Windows.
        with closing(sqlite3.connect(db)) as conn:
            conn.execute("PRAGMA user_version=0")
            conn.commit()
    else:
        shutil.copyfile(out / "fixture.db", db)
    (cfg / "clip-check.request").write_text(key, encoding="utf-8")
    # Synthetic test fixture, confined to this newly created profile.
    (cfg / "settings.ini.legal-consent").write_text(
        "eulaVersion=1\nprivacyVersion=1\nacceptedAtUtc=fixture\nappVersion=ui-clip-test\n", encoding="utf-8")
    (cfg / "settings.ini").write_text(
        f"currentDbPath={db}\nlanguage={LANG[language]}\nuiScalePercent={scale}\n"
        "theme=0\ndefaultPlayerPrompted=1\nenableShowManagerHotkey=0\nvolume=0\n"
        "defaultVolume=0\nautoplayOnSelect=0\n", encoding="utf-8")
    start = time.monotonic()
    result = launch(exe, home, mode, folder / "host.log")
    elapsed = time.monotonic() - start
    (folder / "process.json").write_text(json.dumps(dict(exit=result, seconds=elapsed)), encoding="utf-8")
    if result:
        raise RuntimeError(f"{key} exited {result}; see {folder / 'host.log'}")
    shutil.move(str(cfg / "frames"), str(folder / "frames"))
    record = json.loads((folder / "frames/frames.json").read_text(encoding="utf-8"))
    if mode == "bootstrap":
        seed(out, db)
    if root:
        # Only move the freshly created, marked profile. Retain all files for diagnosis.
        if (cfg / "clip-check.request").read_text(encoding="utf-8") != key:
            raise ValueError("Profile ownership marker changed")
        shutil.move(str(home), str(folder / "profile"))
    return record, elapsed
