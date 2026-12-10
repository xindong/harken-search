"""Scan a fixture library whose names are outside the system ANSI code page.

Isolation-build QA for BUG-20261210-SCAN-ENTRY-ENCODING: emoji and Hangul file
names used to be dropped from the scan because isHiddenPath() built the name
with fs::path::filename().string(). This run scans a fixture folder inside the
pinned isolation root and checks the real library rows and the real diagnostics
JSON the dialog button writes.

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

EMOJI_FILE = 'BOM_Explosion_\U0001f4a5_v02.wav'
HANGUL_FILE = '\ube57\uc18c\ub9ac_rain_loop.wav'
PLAIN_FILE = 'door_open_normal.wav'
TINY_BYTES_FILE = 'zero_placeholder.wav'
EMOJI_DIR = '\ud3f4\ub354_emoji_\U0001f4a5'
INNER_FILE = 'inner_tone.wav'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def utc_now():
    return datetime.now(timezone.utc).isoformat()


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def tone_wav(path, seconds=1, rate=16000, hz=330):
    path.parent.mkdir(parents=True, exist_ok=True)
    samples = b''.join(struct.pack('<h', round(7000 * math.sin(2 * math.pi * hz * i / rate)))
                       for i in range(rate))
    with wave.open(str(path), 'wb') as sound:
        sound.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
        for _ in range(seconds):
            sound.writeframes(samples)


def build_fixtures(root):
    """Only creates a new folder; never deletes or overwrites audio."""
    pack = root / 'qa-fixtures' / ('unicode-pack-' + uuid.uuid4().hex[:6])
    pack.mkdir(parents=True)
    tone_wav(pack / EMOJI_FILE, hz=330)
    tone_wav(pack / HANGUL_FILE, hz=360)
    tone_wav(pack / PLAIN_FILE, hz=390)
    tone_wav(pack / EMOJI_DIR / INNER_FILE, hz=420)
    # Below the 128-byte minimum: a real "no usable audio" row, not a code-page row.
    (pack / TINY_BYTES_FILE).write_bytes(b'RIFF' + b'\x00' * 8)
    return pack


class Qa:
    def __init__(self, driver, runtime, output, timeout=90):
        self.driver, self.runtime, self.output, self.timeout = driver, runtime, output, timeout

    def state(self):
        state = self.driver.command({'cmd': 'scan_dialog_ui', 'action': 'state'})
        require(state['imgui_errors'] == 0, 'ImGui errors: ' + str(state['imgui_debug_log']))
        return state

    @staticmethod
    def has(state, key):
        return any(item['id'] == key for item in state['items'])

    def wait(self, predicate, label, timeout=None):
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        last = {}
        while time.monotonic() < deadline:
            last = self.state()
            if predicate(last):
                return last
            time.sleep(.08)
        raise TimeoutError(label + ': ' + json.dumps(last, ensure_ascii=False)[:800])

    @staticmethod
    def target(state, key):
        matches = [item for item in state['items'] if item['id'] == key]
        require(len(matches) <= 1, 'ambiguous control: ' + key)
        return matches[0] if matches else None

    def click(self, key):
        before = self.wait(lambda s: self.target(s, key) is not None, 'control missing: ' + key, 20)
        for phase in ('hover', 'down', 'up'):
            current = self.wait(lambda s: self.target(s, key) is not None, 'control went away: ' + key, 20)
            left, top, right, bottom = self.target(current, key)['bounds']
            self.driver.command({'cmd': 'scan_dialog_ui', 'action': 'pointer', 'phase': phase,
                                 'x': (left + right) / 2, 'y': (top + bottom) / 2})
            time.sleep(.08)
        return self.wait(lambda s: s['frame'] > before['frame'] + 1, 'no repaint after click: ' + key, 20)


def run(args):
    import win32con
    import win32event
    import win32process

    exe = Path(args.exe).resolve()
    root = Path(args.isolation_root).resolve()
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=False)
    runtime = root / 'profile/runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    desktop = PrivateDesktop()
    driver = Driver(runtime, out)
    qa = Qa(driver, runtime, out)
    report = {'exe': str(exe), 'exe_sha256': sha256(exe), 'isolation_root': str(root),
              'started_at': utc_now(), 'checks': []}

    pack = build_fixtures(root)
    report['fixture_folder'] = str(pack)
    report['fixture_files'] = sorted(p.name for p in pack.rglob('*.wav'))
    process = None

    def stop():
        nonlocal process
        if process is None:
            return
        if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
            state = driver.command({'cmd': 'get_state'})
            if state['main_ui_ready']:
                driver.command({'cmd': 'info_edit_input', 'action': 'exit'})
            else:
                import win32gui
                win32gui.PostMessage(report['identity']['hwnd'], win32con.WM_CLOSE, 0, 0)
        require(win32event.WaitForSingleObject(process, 20000) == win32con.WAIT_OBJECT_0,
                'QA process did not exit')
        process.Close()
        process = None

    try:
        started_at = time.monotonic()
        process, pid = desktop.start(exe)
        identity = driver.command({'cmd': 'magic_eq_identity'}, timeout=60)
        require(identity['pid'] == pid, identity)
        require(Path(identity['isolation_root']).resolve() == root, identity)
        report['identity'] = identity
        wait_state(driver, lambda s: s['main_ui_ready'], 'startup', timeout=90)
        # Font-atlas cost shows up here: adding glyph ranges lengthens startup.
        report['startup_ms'] = round((time.monotonic() - started_at) * 1000)
        state = driver.command({'cmd': 'get_state'})
        if not state.get('db_path'):
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_name',
                            'text': 'UnicodeScan-' + uuid.uuid4().hex[:8]})
            time.sleep(.2)
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_create'})
            state = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress']
                               and not s['new_db_dialog_open'], 'library created')
        database = Path(state['db_path'])

        # Scan the fixture folder through the real scan dialog.
        before = qa.state()
        driver.command({'cmd': 'scan_dialog_ui', 'action': 'setup', 'folders': [str(pack)],
                        'fast': False, 'similar': False})
        qa.wait(lambda s: s['surface'] == 'setup' and s['frame'] > before['frame'] + 1
                and qa.has(s, 'scan.dialog.start'), 'scan setup did not open')
        qa.click('scan.dialog.start')
        result = qa.wait(lambda s: s['surface'] == 'result' and not s['is_scanning']
                         and not s['completion_pending'] and qa.has(s, 'scan.result.done'),
                         'scan did not finish')
        report['result_state'] = {k: result[k] for k in
                                  ('surface', 'phase', 'succeeded', 'failed', 'skipped', 'unprocessed')}
        require(result['phase'] == 'partial', 'a scan with one unreadable file must be partial')
        require(result['succeeded'] == 4, 'four playable fixtures must be ingested: '
                                       + json.dumps(report['result_state']))
        require(result['failed'] == 1, 'only the placeholder must fail: '
                                     + json.dumps(report['result_state']))
        report['checks'].append({'case': 'unicode-names-ingested', 'state': report['result_state']})

        with sqlite3.connect(database.as_uri() + '?mode=ro', uri=True, timeout=5) as connection:
            rows = [(row[0], row[1], row[2]) for row in
                    connection.execute('SELECT file_path, file_size, duration FROM audio_files')]
        report['database_rows'] = rows
        paths = [row[0] for row in rows]
        require(any(EMOJI_FILE in path for path in paths), 'emoji file missing from the library')
        require(any(HANGUL_FILE in path for path in paths), 'hangul file missing from the library')
        require(any(INNER_FILE in path for path in paths), 'file inside an emoji-named folder missing')
        playable = [row for row in rows if row[1] >= 128 and row[2] > 0]
        require(len(playable) == 4, 'four playable fixtures must have real metadata: '
                                   + json.dumps(rows, ensure_ascii=False))
        # The placeholder still gets its row with zero duration; the scanner records it
        # as a "no usable audio" failure, which is the behaviour this card keeps.
        require(any(row[1] < 128 and row[2] == 0 for row in rows),
                'the placeholder must stay a zero-duration row')
        report['checks'].append({'case': 'library-rows', 'rows': rows})
        capture(driver, out / 'scan-result.png')

        # The failure list must name the placeholder itself and never a folder.
        qa.click('scan.result.failures')
        failure_state = qa.wait(lambda s: qa.has(s, 'scan.failures.back'), 'failure list did not open')
        report['failure_rows'] = [item for item in failure_state['items']
                                  if item['id'].startswith('scan.failures.')]
        capture(driver, out / 'failure-list.png')
        qa.click('scan.failures.back')

        # Same builder as the dialog button, without the blocking native dialog.
        diagnostics = root / 'qa-output' / 'scan-diagnostics.json'
        diagnostics.parent.mkdir(parents=True, exist_ok=True)
        exported = driver.command({'cmd': 'settings_ui',
                                   'action': 'scan_failure_diagnostics_export',
                                   'path': str(diagnostics)})
        require(exported.get('ok'), exported)
        require(diagnostics.is_file(), 'diagnostics file missing: ' + str(exported))
        payload = json.loads(diagnostics.read_text(encoding='utf-8'))
        report['diagnostics'] = payload
        report['diagnostics_path'] = str(diagnostics)
        require(payload['app']['ansiCodePage'], 'the ANSI code page must be recorded')
        require(payload['scan']['discovered'] == 5 and payload['scan']['failed'] == 1, payload['scan'])
        categories = [item['category'] for item in payload['failures']]
        require('path' not in categories, 'no entry may be reported as unreadable any more: '
                                         + json.dumps(payload['failures'], ensure_ascii=False))
        require(all(item['file'] for item in payload['failures']), 'every row must name its file')
        require(payload['failures'][0]['file'] == TINY_BYTES_FILE, payload['failures'])
        report['checks'].append({'case': 'diagnostics-bundle', 'categories': categories,
                                 'ansi_code_page': payload['app']['ansiCodePage']})

        stop()
    finally:
        try:
            stop()
        finally:
            desktop.close()

    report['finished_at'] = utc_now()
    (out / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps({'ok': True, 'output': str(out), 'checks': len(report['checks'])}, ensure_ascii=False))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--isolation-root', required=True)
    parser.add_argument('--output', required=True)
    return run(parser.parse_args())


if __name__ == '__main__':
    raise SystemExit(main())
