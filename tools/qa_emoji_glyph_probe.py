"""Capture how the interface renders a name containing an emoji (font glyph probe).

Isolation-build QA for REQ-20261210-EMOJI-GLYPH-FALLBACK. It creates a library
whose name carries an emoji, then captures the window so the same control can be
compared before and after the font change. No user library and no user desktop.

Windows, pywin32 and Pillow required. The EXE must be compiled for the supplied
isolation root. Exit 0: captured; 1: failed.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import sys
from pathlib import Path
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qa_required_library_setup import PrivateDesktop, capture, wait_state  # noqa: E402
from qa_transport_themes import Driver  # noqa: E402

LIBRARY_NAME = '\U0001f4a5\U0001f3b5EmojiGlyphQA'  # 💥🎵 + ASCII


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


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
    report = {'exe': str(exe), 'exe_sha256': sha256(exe), 'isolation_root': str(root),
              'library_name': LIBRARY_NAME, 'started_at': datetime.now(timezone.utc).isoformat()}
    process = None
    try:
        started = time.monotonic()
        process, pid = desktop.start(exe)
        identity = driver.command({'cmd': 'magic_eq_identity'}, timeout=60)
        if identity['pid'] != pid or Path(identity['isolation_root']).resolve() != root:
            raise RuntimeError(f'identity mismatch: {identity}')
        report['identity'] = identity
        wait_state(driver, lambda s: s['main_ui_ready'], 'startup', timeout=90)
        report['startup_ms'] = round((time.monotonic() - started) * 1000)

        state = driver.command({'cmd': 'get_state'})
        if not state.get('db_path'):
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_name',
                            'text': LIBRARY_NAME})
            time.sleep(.25)
            capture(driver, out / 'setup-emoji-name.png')
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_create'})
            state = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress']
                               and not s['new_db_dialog_open'], 'library created')
        else:
            # The library already exists, so its name may have nothing to do with this
            # probe. Open the setup dialog and type the emoji name there: the screenshot
            # must show the target characters, otherwise the capture proves nothing.
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_dialog'})
            wait_state(driver, lambda s: s['new_db_dialog_open'], 'setup dialog did not open')
            driver.command({'cmd': 'info_edit_input', 'action': 'new_db_name',
                            'text': LIBRARY_NAME})
            time.sleep(.25)
            capture(driver, out / 'setup-emoji-name.png')
        report['db_path'] = state['db_path']

        # Leave through the app's own exit so the isolated profile is closed cleanly.
        if process is not None:
            if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
                driver.command({'cmd': 'info_edit_input', 'action': 'exit'})
            report['exit_ok'] = win32event.WaitForSingleObject(process, 20000) == win32con.WAIT_OBJECT_0
            process.Close()
            process = None
    finally:
        # A probe that fails after launching must not leave the app running on the
        # private desktop holding the isolation root.
        try:
            if process is not None:
                import win32api
                import win32con as _wc
                import win32process
                if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
                    try:
                        win32process.TerminateProcess(process, 1)
                    except Exception:
                        pass
                    win32event.WaitForSingleObject(process, 10000)
                process.Close()
        finally:
            desktop.close()

    report['finished_at'] = datetime.now(timezone.utc).isoformat()
    (out / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
    if not report.get('exit_ok', False):
        print(json.dumps({'ok': False, 'error': 'app did not exit cleanly', 'output': str(out)},
                         ensure_ascii=False), file=sys.stderr)
        return 1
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
