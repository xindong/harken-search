"""Verify the batch relink panel shows live stage, folder and counters.

Runs a pinned preview EXE on a private desktop. Everything happens inside the
compile-time isolation root: a synthetic library, a missing-file fixture and a
deep folder the scan really walks. No input or desktop switch reaches the user's
desktop, and no real library is opened.

The relink panel is driven through the `relink_qa` QA command, which calls the
same start path the panel button calls. Frames come from the application's own
`capture_preview_frame`, never a desktop grab.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import stat
import sys
import time
import uuid
import wave
from datetime import datetime, timezone
from pathlib import Path

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver

NOISE_DIRS = 500
NOISE_FILES_PER_DIR = 1000
LIBRARY_FILES = ("relink-alpha", "relink-bravo", "relink-charlie")


def absolute(path: Path) -> Path:
    return Path(os.path.abspath(path))


def reject_reparse(path: Path) -> None:
    for candidate in (path, *path.parents):
        try:
            attributes = candidate.lstat().st_file_attributes
        except FileNotFoundError:
            continue
        if attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError(f'Reparse points are not allowed: {candidate}')


def exe_has_root(image: bytes, root: Path) -> bool:
    return b'\0' + root.as_posix().lower().encode('utf-8') + b'\0' in image.lower().replace(b'\\', b'/')


def read_cache(cache: Path) -> dict:
    flags = {}
    for line in cache.read_text(encoding='utf-8-sig').splitlines():
        key, equals, value = line.partition('=')
        if equals:
            flags[key.partition(':')[0]] = value
    return flags


def preflight(args):
    if not __debug__:
        raise RuntimeError('Run QA with assertions enabled (do not use python -O)')
    exe = args.exe.resolve(strict=True)
    root = absolute(args.isolation_root)
    output = absolute(args.output)
    if output.exists() or output.is_relative_to(root) or root.is_relative_to(output):
        raise ValueError('Use a new output directory separate from the isolation root')
    for path in (root, output):
        if not path.parent.is_dir():
            raise ValueError(f'Expected an existing parent for {path}')
        reject_reparse(path)
    if not exe.is_file() or exe.name.casefold() != 'harkensearch.exe':
        raise ValueError(f'Expected a Harken application EXE: {exe}')
    flags = read_cache(args.build_cache)
    for name, expected in {'ARIS_PREVIEW_ISOLATION': 'ON', 'AURA_BUILD_DIAGNOSTICS': 'ON',
                           'AURA_INTERNAL_BETA': 'OFF'}.items():
        if flags.get(name) != expected:
            raise ValueError(f'The EXE build cache must have {name}={expected}')
    pinned = Path(flags.get('ARIS_PREVIEW_ISOLATION_ROOT', ''))
    if not pinned.is_absolute() or absolute(pinned) != root:
        raise ValueError(f'--isolation-root must match ARIS_PREVIEW_ISOLATION_ROOT: {pinned}')
    image = exe.read_bytes()
    channels = (b'relink_qa\0', b'capture_preview_frame\0', b'settings_ui\0', b'magic_eq_identity\0')
    if not image.startswith(b'MZ') or not exe_has_root(image, root) or not all(
            channel in image for channel in channels):
        raise ValueError('EXE lacks the pinned root or the required QA commands')
    runtime = root / 'profile/runtime'
    for pending in (runtime / 'qa_cmd.json', root / 'relink-progress-qa.lock'):
        if pending.exists():
            raise RuntimeError(f'Isolation root has an outstanding QA command: {pending}')
    return exe, root, output, hashlib.sha256(image).hexdigest()


def grab(driver, scratch, stem):
    """Frame grab straight to PPM: the scan is short, so decoding is deferred.

    The capture path must live inside the compile-time isolation root, so the
    raw frames land in the root's temp folder and become review PNGs later.
    """
    destination = scratch / f'{stem}.ppm'
    driver.command({'cmd': 'capture_preview_frame', 'path': str(destination)})
    deadline = time.monotonic() + 15
    size = -1
    while time.monotonic() < deadline:
        try:
            current = destination.stat().st_size
            if current > 1024 and current == size:
                return destination
            size = current
        except OSError:
            pass
        time.sleep(.02)
    raise TimeoutError('No complete rendered frame')


def finish_frames(ppm_paths, output):
    """Turn the captured PPM frames into review PNGs in the output folder."""
    from PIL import Image
    made = []
    for path in ppm_paths:
        with Image.open(path) as image:
            image.load()
            if len(image.getcolors(min(image.width * image.height, 65536)) or []) < 16:
                raise RuntimeError(f'Rendered frame is blank: {path}')
            png = output / (path.stem + '.png')
            image.save(png)
        path.unlink(missing_ok=True)
        made.append(png)
    return made


def make_wav(path: Path, frequency: int, seconds: float = 0.25) -> None:
    rate = 22050
    frames = int(rate * seconds)
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), 'wb') as audio:
        audio.setnchannels(1)
        audio.setsampwidth(2)
        audio.setframerate(rate)
        audio.writeframes(b''.join(
            int(4000 * math.sin(2 * math.pi * frequency * index / rate)).to_bytes(2, 'little', signed=True)
            for index in range(frames)))


def build_library(folder: Path) -> list[Path]:
    folder.mkdir(parents=True, exist_ok=False)
    made = []
    for index, name in enumerate(LIBRARY_FILES + ('relink-delta', 'relink-echo', 'relink-foxtrot')):
        path = folder / f'{name}.wav'
        make_wav(path, 220 + index * 55)
        made.append(path)
    return made


def build_noise_tree(folder: Path) -> int:
    """A folder the scan really walks: this is what makes progress observable."""
    folder.mkdir(parents=True, exist_ok=False)
    written = 0
    for directory in range(NOISE_DIRS):
        target = folder / f'bulk-{directory:03d}'
        target.mkdir()
        for index in range(NOISE_FILES_PER_DIR):
            with open(target / f'noise-{directory:03d}-{index:04d}.bin', 'wb'):
                pass
            written += 1
    return written


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--build-cache', type=Path, required=True)
    parser.add_argument('--isolation-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--skip-fixture', action='store_true')
    args = parser.parse_args(argv)

    exe, root, out, exe_sha = preflight(args)
    library = root / 'library'
    noise = root / 'noise'
    candidates = root / 'candidates'
    if not args.skip_fixture:
        if root.exists() and any(root.iterdir()):
            raise ValueError('Use an empty isolation root for a fresh fixture')
    out.mkdir(parents=True, exist_ok=False)

    samples: list[dict] = []
    frames: list[Path] = []
    checks: list[dict] = []
    report = {'exe': str(exe), 'exe_sha256': exe_sha, 'isolation_root': str(root),
              'started_at': datetime.now(timezone.utc).isoformat(), 'checks': checks}

    scratch = root / 'temp' / 'qa-frames'
    scratch.mkdir(parents=True, exist_ok=True)
    desktop = PrivateDesktop()
    process = None
    driver = Driver(root / 'profile/runtime', out)

    def send(payload, timeout=60, retries=2):
        """A stalled command must not poison the run: drop it and ask again."""
        for attempt in range(retries + 1):
            try:
                return driver.command(payload, timeout=timeout)
            except TimeoutError:
                pending = root / 'profile' / 'runtime' / 'qa_cmd.json'
                if attempt == retries or not pending.exists():
                    raise
                pending.unlink()
                time.sleep(.5)
        raise AssertionError('unreachable')

    def start():
        nonlocal process
        runtime = root / 'profile' / 'runtime'
        runtime.mkdir(parents=True, exist_ok=True)
        process, pid = desktop.start(exe, environment_overrides={'AURA_RUNTIME_ROOT': str(runtime)})
        identity = send({'cmd': 'magic_eq_identity'}, timeout=120)
        assert identity['pid'] == pid, identity
        assert Path(identity['exe_path']).resolve() == exe, identity
        assert Path(identity['isolation_root']).resolve() == root, identity
        report['identity'] = identity
        wait_state(driver, lambda s: s['main_ui_ready'], 'Startup must finish', timeout=90)
        return identity

    def stop():
        nonlocal process
        if process is None:
            return
        import win32con
        import win32event
        import win32gui
        import win32process
        if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
            send({'cmd': 'info_edit_input', 'action': 'exit'}, retries=0)
            if win32event.WaitForSingleObject(process, 5000) == win32con.WAIT_TIMEOUT:
                win32gui.PostMessage(report['identity']['hwnd'], win32con.WM_CLOSE, 0, 0)
        assert win32event.WaitForSingleObject(process, 20000) == win32con.WAIT_OBJECT_0, 'QA process did not exit'
        assert win32process.GetExitCodeProcess(process) == 0, 'QA process failed during exit'
        process.Close()
        process = None

    try:
        if not args.skip_fixture:
            library_files = build_library(library)
            identity = start()
            state = driver.command({'cmd': 'get_state'})
            assert not state['db_path'], 'Use an empty isolated profile'
            wait_state(driver, lambda s: s['new_db_dialog_open'], 'Setup dialog required', timeout=15)
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_name',
                            'text': 'RelinkProgressQA-' + uuid.uuid4().hex[:8]})
            time.sleep(.15)
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_create'})
            state = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress']
                               and not s['new_db_dialog_open'], 'Empty library must open', timeout=60)
            library_db = Path(state['db_path'])
            started = driver.command({'cmd': 'scan_folder', 'path': str(library), 'recursive': True,
                                      'cache_waveforms': False})
            assert started['ok'] and started['started'], started
            state = wait_state(driver, lambda s: s['total_count'] == len(library_files)
                               and not s['scan_status']['scanning'], 'Library scan must import the fixture', timeout=180)
            assert state['total_count'] == len(library_files), state
            checks.append({'case': 'library-scan-imports-fixture', 'total': state['total_count'],
                           'db_path': str(library_db)})
            report['library_db'] = str(library_db)

            # A deep folder registered as a second library root makes the scan
            # really take time and gives the folder counter something to walk.
            noise_count = build_noise_tree(noise)
            added = driver.command({'cmd': 'scan_folder', 'path': str(noise), 'recursive': True,
                                    'cache_waveforms': False})
            assert added['ok'] and added['started'], added
            wait_state(driver, lambda s: not s['scan_status']['scanning'],
                       'Noise root registration scan must finish', timeout=600)
            # The scan focuses the new folder in the filter bar; clear it so the
            # library rows stay visible and countable.
            driver.command({'cmd': 'clear_folder_filter'})
            wait_state(driver, lambda s: not s['folder_filter']['active'],
                       'Folder filter must clear after the registration scan', timeout=30)
            # The import scan leaves its result dialog up; close it so the relink
            # window is not captured behind a modal.
            for _ in range(2):
                driver.command({'cmd': 'info_edit_input', 'action': 'escape_down'})
                time.sleep(.1)
                driver.command({'cmd': 'info_edit_input', 'action': 'escape_up'})
                time.sleep(.3)
            # Close the app first: the live library watcher rescans on file
            # changes and would reconcile the missing rows away. Files that
            # disappear while the app is closed are exactly the case relink is
            # for, and that is what this fixture reproduces.
            stop()
            time.sleep(.5)

            # Take three of the six files away and put copies (same name and size)
            # into the extra folder the relink scan will look at last.
            (candidates / '0-match').mkdir(parents=True, exist_ok=True)
            for path in library_files[:2]:
                (candidates / '0-match' / path.name).write_bytes(path.read_bytes())
            second = candidates / '1-match-secondary'
            second.mkdir(parents=True, exist_ok=True)
            (second / library_files[1].name).write_bytes(library_files[1].read_bytes())
            for path in library_files[:3]:
                path.unlink()
            report['fixture'] = {'noise_files': noise_count, 'missing': [p.name for p in library_files[:3]],
                                 'candidates': [str(candidates / '0-match'), str(second)]}
            if not library_db.is_file():
                raise RuntimeError('Fixture library database is missing')
            # Reopen the library: the rows stay, the files behind three of them
            # are gone, and nothing has rescanned them away.
            start()
            state = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress']
                               and s['main_ui_ready'], 'Fixture library must reopen for the relink run',
                               timeout=180)
            import sqlite3
            connection = sqlite3.connect(f'file:{library_db.as_posix()}?mode=ro', uri=True)
            try:
                row_count = connection.execute('SELECT COUNT(*) FROM audio_files').fetchone()[0]
            finally:
                connection.close()
            assert row_count == len(library_files), f'expected {len(library_files)} rows, got {row_count}'
        else:
            if not library.is_dir() or not candidates.is_dir():
                raise ValueError('--skip-fixture needs the prepared root')
            identity = start()
            state = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress'],
                               'Existing fixture library must reopen', timeout=180)
            library_db = Path(state['db_path'])

        # The batch relink panel is its own dock module now: open it the same way
        # the Tools menu item does (show flag + panel visible), then walk the
        # dock placements a user can reach by dragging its title.
        def drawn(state, frame):
            return (state['window_visible'] and 0 < state['panel_frame']
                    and frame - state['panel_frame'] <= 3)

        driver.command({'cmd': 'relink_qa', 'action': 'open'})
        opened = wait_panel(driver, lambda s: drawn(s, s['frame']), 'Relink window must open')
        time.sleep(.3)
        placements = {}
        for side in ('right', 'bottom', 'left', 'float'):
            driver.command({'cmd': 'relink_qa', 'action': 'dock', 'side': side})
            placed = wait_panel(driver, lambda s: drawn(s, s['frame'])
                                and (s['window_floating'] if side == 'float' else not s['window_floating']),
                                f'Relink window must be {side}')
            time.sleep(.25)
            frame = grab(driver, scratch, f'relink-dock-{side}')
            frames.append(frame)
            placements[side] = {'state': placed, 'frame': str(frame)}
        checks.append({'case': 'dock-module-open-and-placements', 'placements': placements})

        # Return to the default right dock for the scanning evidence.
        driver.command({'cmd': 'relink_qa', 'action': 'dock', 'side': 'right'})
        wait_panel(driver, lambda s: drawn(s, s['frame']) and not s['window_floating'],
                   'Relink window back on the right dock')
        time.sleep(.2)
        idle = driver.command({'cmd': 'relink_qa'})
        frames.append(grab(driver, scratch, 'relink-idle'))

        probe_counts = {'before_open': driver.command({'cmd': 'get_state'})['total_count']}
        driver.command({'cmd': 'relink_qa', 'action': 'root', 'path': str(candidates)})
        driver.command({'cmd': 'relink_qa', 'action': 'start'})
        probe_counts['after_start'] = driver.command({'cmd': 'get_state'})['total_count']
        checks.append({'case': 'row-count-probe', 'counts': probe_counts})
        time.sleep(.12)

        scanned_frames = 0
        deadline = time.monotonic() + 240
        observed_stages = set()
        last_capture = 0.0
        while time.monotonic() < deadline:
            status = driver.command({'cmd': 'relink_qa'})
            samples.append({key: status[key] for key in (
                'status', 'stage', 'root_index', 'root_total', 'current_root', 'missing_records',
                'scanned', 'matched', 'can_link', 'need_choice', 'not_found', 'update_failures')})
            observed_stages.add(status['stage'])
            if status['status'] != 'searching':
                break
            now = time.monotonic()
            # ~15 fps: one frame per loop pass while the scan is really running.
            if status['stage'] == 'scanning' and now - last_capture >= 0.06 and scanned_frames < 60:
                last_capture = now
                if status['scanned'] > 0:
                    frames.append(grab(driver, scratch, f'relink-scanning-{scanned_frames:02d}'))
                    scanned_frames += 1
            time.sleep(.02)
        final = driver.command({'cmd': 'relink_qa'})
        frames.append(grab(driver, scratch, 'relink-completed'))
        (out / 'relink-states.json').write_text(json.dumps(
            {'samples': samples, 'final': final}, ensure_ascii=False, indent=1), encoding='utf-8')

        scanning = [s for s in samples if s['stage'] == 'scanning']
        assert observed_stages <= {'idle', 'collecting', 'indexing', 'scanning'}, observed_stages
        assert 'scanning' in observed_stages, observed_stages
        assert scanning, 'No scanning sample was observed'
        assert all(s['root_total'] == 3 for s in scanning), scanning[:3]
        assert all(s['current_root'] for s in scanning), scanning[:3]
        root_names = {Path(s['current_root']).name.casefold() for s in scanning}
        assert root_names <= {library.name.casefold(), noise.name.casefold(), candidates.name.casefold()}, root_names
        scanned_values = [s['scanned'] for s in scanning]
        assert max(scanned_values) > min(scanned_values), scanned_values[:5]
        assert max(scanned_values) > NOISE_DIRS * NOISE_FILES_PER_DIR // 2, scanned_values[-3:]
        matched_values = [s['matched'] for s in scanning]
        # The candidate folders sort first, so the match count is complete early;
        # it must never move backwards and must end at the two matching records.
        assert all(later >= earlier for earlier, later in zip(matched_values, matched_values[1:])), matched_values
        assert matched_values[0] == 0 and matched_values[-1] == 2, matched_values
        checks.append({'case': 'live-stage-folder-and-counters',
                       'stages': sorted(observed_stages), 'samples': len(samples),
                       'scanned_first': scanned_values[0], 'scanned_last': scanned_values[-1],
                       'matched_first': matched_values[0], 'matched_last': matched_values[-1],
                       'roots': sorted({s['current_root'] for s in scanning})})

        assert scanned_frames >= 6, f'Only {scanned_frames} scanning frames captured'
        assert final['status'] == 'completed', final
        assert final['can_link'] == 1 and final['need_choice'] == 1 and final['not_found'] == 1, final
        checks.append({'case': 'completed-classifies-three-outcomes', 'state': final})

        # Not applying anything must leave the stored paths untouched.
        stop()
        import sqlite3
        connection = sqlite3.connect(f'file:{library_db.as_posix()}?mode=ro', uri=True)
        try:
            rows = connection.execute(
                'SELECT file_name, file_path FROM audio_files ORDER BY file_name').fetchall()
        finally:
            connection.close()
        assert all(str(library) in row[1].replace('/', '\\') or str(library) in row[1] for row in rows), rows
        checks.append({'case': 'no-path-update-without-confirmation', 'rows': len(rows)})
        report['rows_after'] = rows
    finally:
        try:
            stop()
        finally:
            desktop.close()

    frames = finish_frames(frames, out)
    report['finished_at'] = datetime.now(timezone.utc).isoformat()
    (out / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=1), encoding='utf-8')
    write_gif(frames, out / 'relink-progress.gif')
    print(json.dumps({'ok': True, 'checks': [check['case'] for check in checks],
                      'frames': [p.name for p in frames]}, ensure_ascii=False))
    return 0


def wait_panel(driver, predicate, label, timeout=25):
    deadline = time.monotonic() + timeout
    last = {}
    while time.monotonic() < deadline:
        last = driver.command({'cmd': 'relink_qa'})
        if predicate(last):
            return last
        time.sleep(.08)
    raise AssertionError(f'{label}: {last}')


def write_gif(frames, destination, scan_ms=66, hold_first_ms=900, hold_last_ms=1600):
    """15 fps while the scan runs, with a readable hold on start and result."""
    from PIL import Image
    images = []
    durations = []
    for index, path in enumerate(frames):
        with Image.open(path) as image:
            images.append(image.convert('RGB').copy())
        if index == 0:
            durations.append(hold_first_ms)
        elif index == len(frames) - 1:
            durations.append(hold_last_ms)
        else:
            durations.append(scan_ms)
    if not images:
        return
    # Keep the GIF inside the review budget: bounded width, one colour palette.
    scaled = []
    for image in images:
        if image.width > 1280:
            height = round(image.height * 1280 / image.width)
            image = image.resize((1280, height), Image.LANCZOS)
        scaled.append(image)
    scaled[0].save(destination, save_all=True, append_images=scaled[1:],
                   duration=durations, loop=0, optimize=True)


if __name__ == '__main__':
    raise SystemExit(main())
