"""Drive an isolated QA build through scripted pointer steps and capture native frames.

Steps file (JSON list): {"theme":N} {"view":"browser|database"} {"hover":[x,y]}
{"click":[x,y]} {"wait":seconds} {"shot":"name"} {"sidebar":1}. Pointer input is injected
inside the isolated process; the shared mouse and keyboard are never used.
Usage: qa_browser_tree_style.py --exe E --isolation-root R --output NEW_DIR --steps steps.json
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import time

from PIL import Image
from qa_scan_speed import EvidenceDriver, SharedLock, contains_root_literal, ensure_root_idle


def run(args):
    exe, root, out = args.exe.resolve(), args.isolation_root.resolve(), args.output.resolve()
    if not exe.is_file() or not contains_root_literal(exe, root):
        raise ValueError('Executable lacks the exact compiled isolation root; refusing launch')
    if out.exists():
        raise ValueError('Output must be a new directory')
    runtime = root / 'profile/runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    lock = SharedLock(runtime, out)
    out.mkdir(parents=True)
    lock.acquire()
    state = {'exited': True}
    try:
        ensure_root_idle(exe, root)
        _run(args, exe, root, out, runtime, lock, state)
    finally:
        lock.release(process_exited=state['exited'])


def _run(args, exe, root, out, runtime, lock, state):
    import win32con
    import win32gui
    settings = root / 'profile/Local/HarkenSearch/settings.ini'
    db = root / 'profile/Local/HarkenSearch/Database/TreeStyleQA/main.db'
    db.parent.mkdir(parents=True, exist_ok=True)
    if not db.exists():
        sqlite3.connect(db).close()
    settings.parent.mkdir(parents=True, exist_ok=True)
    settings.write_text('\n'.join(['viewMode=1', 'activeSidebarSection=1', 'folderTreePathMode=1',
                                   'showWelcomeOnStartup=0', 'defaultPlayerPrompted=1',
                                   'closeButtonAction=2', f'uiScalePercent={args.scale}', f'currentDbPath={db}', '']), encoding='utf-8')
    frames = root / 'frames' / out.name
    frames.mkdir(parents=True, exist_ok=False)
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = win32con.SW_SHOWNOACTIVATE
    env = dict(os.environ, AURA_HARNESS_MULTI_INSTANCE='1', AURA_HARNESS_LANE_KIND='folder-search',
               AURA_DISABLE_SINGLE_INSTANCE='1')
    process = subprocess.Popen([str(exe)], cwd=exe.parent, env=env, startupinfo=startup)
    state['exited'] = False
    hwnd = None
    shots = []
    try:
        driver = EvidenceDriver(runtime, out, lock)
        identity = driver.command({'cmd': 'magic_eq_identity'}, timeout=45)
        if identity['pid'] != process.pid or Path(identity['isolation_root']).resolve() != root:
            raise RuntimeError('QA process identity differs from pinned executable/profile')
        hwnd = identity['hwnd']
        deadline = time.monotonic() + 45
        while not driver.command({'cmd': 'get_state'}).get('main_ui_ready'):
            if time.monotonic() > deadline:
                raise TimeoutError('Main UI did not become ready')
            time.sleep(.2)
        win32gui.SetWindowPos(hwnd, 0, 40, 40, args.width, args.height,
                              win32con.SWP_NOZORDER | win32con.SWP_NOACTIVATE)
        win32gui.ShowWindow(hwnd, win32con.SW_SHOWNOACTIVATE)
        driver.command({'cmd': 'folder_search_sidebar', 'section': 1})
        for step in json.loads(Path(args.steps).read_text(encoding='utf-8')):
            if 'theme' in step:
                driver.command({'cmd': 'set_theme', 'theme': step['theme']})
            elif 'view' in step:
                driver.command({'cmd': 'set_view_mode', 'mode': step['view']})
            elif 'sidebar' in step:
                driver.command({'cmd': 'folder_search_sidebar', 'section': step['sidebar']})
            elif 'scan' in step:
                driver.command({'cmd': 'qa_rightclick_scan', 'path': step['scan'], 'cache_waveforms': False})
                end = time.monotonic() + 90
                finished = False
                while time.monotonic() < end:
                    st = driver.command({'cmd': 'scan_status'})
                    if not st['scanning'] and not st['scan_completion_pending'] and st.get('scan_started_at_ms', 0) > 0:
                        finished = True
                        break
                    time.sleep(.5)
                if not finished:
                    raise TimeoutError('Scan did not finish within 90 seconds; refusing to capture an unprepared tree')
                time.sleep(1.5)
            elif 'type' in step:
                driver.command({'cmd': 'info_edit_input', 'action': 'text', 'text': step['type']})
                time.sleep(.8)
            elif 'wait' in step:
                time.sleep(step['wait'])
            elif 'hover' in step:
                x, y = step['hover']
                driver.command({'cmd': 'folder_search_pointer', 'phase': 'hover', 'x': x, 'y': y})
                time.sleep(.3)
            elif 'click' in step:
                x, y = step['click']
                driver.command({'cmd': 'folder_search_pointer', 'phase': 'hover', 'x': x, 'y': y})
                time.sleep(.25)
                driver.command({'cmd': 'folder_search_pointer', 'phase': 'down', 'x': x, 'y': y})
                time.sleep(.15)
                driver.command({'cmd': 'folder_search_pointer', 'phase': 'up', 'x': x, 'y': y})
                time.sleep(.5)
            elif 'shot' in step:
                time.sleep(.4)
                raw = frames / f"{step['shot']}.ppm"
                driver.command({'cmd': 'capture_preview_frame', 'path': str(raw)})
                end = time.monotonic() + 10
                while not raw.exists() and time.monotonic() < end:
                    time.sleep(.1)
                image = Image.open(raw).convert('RGB')
                path = out / f"{step['shot']}.png"
                image.save(path)
                shots.append({'name': step['shot'], 'path': str(path), 'size': image.size,
                              'sha256': hashlib.sha256(path.read_bytes()).hexdigest()})
        (out / 'report.json').write_text(json.dumps(
            {'exe': str(exe), 'exe_sha256': hashlib.sha256(exe.read_bytes()).hexdigest(),
             'shots': shots, 'input': 'isolated pointer injection; no shared mouse input'},
            ensure_ascii=False, indent=2), encoding='utf-8')
        print(f'PASS: {len(shots)} frames in {out}')
    finally:
        try:
            if hwnd and win32gui.IsWindow(hwnd):
                win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
        finally:
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.terminate()
                process.wait(timeout=10)
            finally:
                state['exited'] = process.poll() is not None


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--exe', type=Path, required=True)
    p.add_argument('--isolation-root', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--steps', type=Path, required=True)
    p.add_argument('--scale', type=int, default=100)
    p.add_argument('--width', type=int, default=1400)
    p.add_argument('--height', type=int, default=900)
    run(p.parse_args())
