"""A file with no audio must not be stored, only reported.

Isolation-build QA for BUG-20261210-EMPTY-FILE-IMPORTED. Scans a fixture folder
holding one playable WAV and one file below the decodable minimum, then checks:

  * the library holds only the playable WAV (no silent row with zero duration),
  * the tiny file still appears in the failure list, named, as "no playable audio",
  * the result counts stay truthful (discovered 2, ingested 1, failed 1).

Windows, pywin32 and Pillow required. The EXE must be compiled for the supplied
isolation root. Nothing reaches the user's desktop.
Exit 0: every check passed (QA evidence, not human acceptance).
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import sqlite3
import struct
import sys
import time
import uuid
import wave

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qa_required_library_setup import PrivateDesktop, capture, wait_state  # noqa: E402
from qa_transport_themes import Driver  # noqa: E402

GOOD_FILE = 'kick_playable.wav'
EMPTY_FILE = 'empty_placeholder.wav'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def tone_wav(path, seconds=1, rate=16000, hz=300):
    samples = b''.join(struct.pack('<h', round(7000 * math.sin(2 * math.pi * hz * i / rate)))
                       for i in range(rate))
    with wave.open(str(path), 'wb') as sound:
        sound.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
        for _ in range(seconds):
            sound.writeframes(samples)


def build_fixtures(root):
    pack = root / 'qa-fixtures' / ('empty-pack-' + uuid.uuid4().hex[:6])
    pack.mkdir(parents=True)
    tone_wav(pack / GOOD_FILE)
    # 12 bytes: below the 128-byte decodable minimum, so the scanner gives up.
    (pack / EMPTY_FILE).write_bytes(b'RIFF' + b'\x00' * 8)
    return pack


def run(args):
    import win32con
    import win32event

    exe = Path(args.exe).resolve()
    root = Path(args.isolation_root).resolve()
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=False)
    runtime = root / 'profile/runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    desktop = PrivateDesktop()
    driver = Driver(runtime, out)
    report = {'exe': str(exe), 'exe_sha256': sha256(exe), 'started_at': datetime.now(timezone.utc).isoformat()}
    pack = build_fixtures(root)
    report['fixture_folder'] = str(pack)
    process = None

    def state():
        return driver.command({'cmd': 'scan_dialog_ui', 'action': 'state'})

    def has(snapshot, key):
        return any(item['id'] == key for item in snapshot['items'])

    def target(snapshot, key):
        matches = [item for item in snapshot['items'] if item['id'] == key]
        require(len(matches) <= 1, 'ambiguous control: ' + key)
        return matches[0] if matches else None

    def wait(predicate, label, timeout=90):
        deadline = time.monotonic() + timeout
        last = {}
        while time.monotonic() < deadline:
            last = state()
            if predicate(last):
                return last
            time.sleep(.08)
        raise TimeoutError(label + ': ' + json.dumps(last, ensure_ascii=False)[:600])

    def click(key):
        before = wait(lambda s: target(s, key) is not None, 'control missing: ' + key, 20)
        for phase in ('hover', 'down', 'up'):
            current = wait(lambda s: target(s, key) is not None, 'control went away: ' + key, 20)
            left, top, right, bottom = target(current, key)['bounds']
            driver.command({'cmd': 'scan_dialog_ui', 'action': 'pointer', 'phase': phase,
                            'x': (left + right) / 2, 'y': (top + bottom) / 2})
            time.sleep(.08)
        return wait(lambda s: s['frame'] > before['frame'] + 1, 'no repaint after click: ' + key, 20)

    def stop():
        nonlocal process
        if process is None:
            return
        if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
            info = driver.command({'cmd': 'get_state'})
            if info['main_ui_ready']:
                driver.command({'cmd': 'info_edit_input', 'action': 'exit'})
            else:
                import win32gui
                win32gui.PostMessage(report['identity']['hwnd'], win32con.WM_CLOSE, 0, 0)
        require(win32event.WaitForSingleObject(process, 20000) == win32con.WAIT_OBJECT_0,
                'QA process did not exit')
        process.Close()
        process = None

    try:
        process, pid = desktop.start(exe)
        identity = driver.command({'cmd': 'magic_eq_identity'}, timeout=60)
        require(identity['pid'] == pid, identity)
        report['identity'] = identity
        wait_state(driver, lambda s: s['main_ui_ready'], 'startup', timeout=90)
        info = driver.command({'cmd': 'get_state'})
        if not info.get('db_path'):
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_name',
                            'text': 'EmptyIngest-' + uuid.uuid4().hex[:8]})
            time.sleep(.2)
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_create'})
            info = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress']
                              and not s['new_db_dialog_open'], 'library created')
        database = Path(info['db_path'])

        before = state()
        driver.command({'cmd': 'scan_dialog_ui', 'action': 'setup', 'folders': [str(pack)],
                        'fast': False, 'similar': False})
        wait(lambda s: s['surface'] == 'setup' and s['frame'] > before['frame'] + 1
             and has(s, 'scan.dialog.start'), 'scan setup did not open')
        click('scan.dialog.start')
        result = wait(lambda s: s['surface'] == 'result' and not s['is_scanning']
                      and not s['completion_pending'] and has(s, 'scan.result.done'),
                      'scan did not finish')
        report['result_state'] = {k: result[k] for k in
                                  ('surface', 'phase', 'succeeded', 'failed', 'skipped', 'unprocessed')}
        require(result['succeeded'] == 1 and result['failed'] == 1,
                'counts must stay truthful: ' + json.dumps(report['result_state']))

        with sqlite3.connect(database.as_uri() + '?mode=ro', uri=True, timeout=5) as connection:
            rows = [(row[0], row[1], row[2]) for row in
                    connection.execute('SELECT file_path, file_size, duration FROM audio_files')]
        report['database_rows'] = rows
        require(len(rows) == 1, 'only the playable WAV may be stored: '
                               + json.dumps(rows, ensure_ascii=False))
        require(GOOD_FILE in rows[0][0], 'stored row must be the playable WAV: ' + rows[0][0])
        require(not any(EMPTY_FILE in row[0] for row in rows),
                'a file with no audio must not become a library row')
        capture(driver, out / 'library-after-scan.png')

        click('scan.result.failures')
        failure_state = wait(lambda s: has(s, 'scan.failures.back'), 'failure list did not open')
        report['failure_items'] = [item['id'] for item in failure_state['items']]
        capture(driver, out / 'failure-list.png')
        click('scan.failures.back')

        # A screenshot cannot prove the row names the file and explains why, so read the
        # same rows the dialog renders, through the diagnostics bundle (same builder).
        diagnostics = root / 'qa-output' / 'scan-diagnostics.json'
        diagnostics.parent.mkdir(parents=True, exist_ok=True)
        exported = driver.command({'cmd': 'settings_ui',
                                   'action': 'scan_failure_diagnostics_export',
                                   'path': str(diagnostics)})
        require(exported.get('ok'), exported)
        payload = json.loads(diagnostics.read_text(encoding='utf-8'))
        report['diagnostics'] = payload
        failures = payload['failures']
        require(len(failures) == 1, 'exactly one failure row expected: ' + json.dumps(failures, ensure_ascii=False))
        row = failures[0]
        require(row['file'] == EMPTY_FILE, 'the failure row must name ' + EMPTY_FILE + ': ' + row['file'])
        require(row['category'] == 'empty', 'the empty file must be classified as empty: ' + row['category'])
        require('bytes, minimum' in row['message'],
                'the reason must carry the recorded size: ' + row['message'])

        stop()
    finally:
        try:
            stop()
        finally:
            desktop.close()

    report['finished_at'] = datetime.now(timezone.utc).isoformat()
    (out / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps({'ok': True, 'output': str(out)}, ensure_ascii=False))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--isolation-root', required=True)
    parser.add_argument('--output', required=True)
    return run(parser.parse_args())


if __name__ == '__main__':
    raise SystemExit(main())
