"""Real isolated run of the local scan failure reports.

One failing scan, then a restart, then open 设置 → 数据库维护 → 查看失败记录 and
read the same report back. Also proves the 30-day cleanup deletes only expired
reports and leaves the library untouched.

Requires the pinned isolation EXE (ARIS_PREVIEW_ISOLATION) and pywin32 + Pillow.
All fixtures, reports and screenshots stay inside the isolation root and the
output directory; no input reaches the owner's desktop.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import struct
import sys
import time
import traceback
import uuid
import wave
from datetime import datetime, timezone
from pathlib import Path

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver

QA_ROOT = Path('D:/Harken-QA')
DAY_MS = 24 * 60 * 60 * 1000


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def inside(path: Path, parent: Path) -> bool:
    path, parent = path.resolve(), parent.resolve()
    return path == parent or path.is_relative_to(parent)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def save_json(path: Path, value) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding='utf-8')


def library_rows(db_path: str) -> int:
    """Count real library rows, so cleanup can be proven not to touch them."""
    import sqlite3
    connection = sqlite3.connect(f'file:{Path(db_path).as_posix()}?mode=ro', uri=True)
    try:
        return connection.execute('select count(*) from audio_files').fetchone()[0]
    finally:
        connection.close()


def make_good_wav(path: Path, seconds=1, hz=440) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    frames = b''.join(struct.pack('<h', round(7000 * math.sin(2 * math.pi * hz * i / 16000)))
                      for i in range(16000))
    with wave.open(str(path), 'wb') as sound:
        sound.setparams((1, 2, 16000, 0, 'NONE', 'not compressed'))
        for _ in range(seconds):
            sound.writeframes(frames)


def make_corrupt_wav(path: Path) -> None:
    """A .wav below the scanner's minimum audio size: a real file that cannot be audio."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b'RIFF' + b'\xff' * 52)


class SettingsUi:
    """Real clicks on the settings window through the isolation QA channel."""

    def __init__(self, driver: Driver, hwnd: int):
        self.driver, self.hwnd = driver, hwnd

    def state(self):
        return self.driver.command({'cmd': 'settings_ui'})

    def settle(self):
        first = self.state()['frame']
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            value = self.state()
            if value['frame'] > first + 2:
                return value
            time.sleep(0.04)
        raise TimeoutError('settings frame did not advance')

    @staticmethod
    def find(snapshot, key):
        found = next((item for item in snapshot['items'] if item['id'] == key), None)
        require(found is not None,
                f'未找到设置控件 {key}；现有：{sorted(item["id"] for item in snapshot["items"])[:40]}')
        left, top, right, bottom = found['bounds']
        require(right > left and bottom > top, f'{key} 的可点区域无效：{found}')
        return found

    def wait(self, key, label, timeout=15):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            snapshot = self.settle()
            if any(item['id'] == key for item in snapshot['items']):
                return snapshot
            time.sleep(0.05)
        raise TimeoutError(label)

    def _pointer(self, x, y):
        import win32gui
        ox, oy = win32gui.ClientToScreen(self.hwnd, (0, 0))
        for phase in ('hover', 'down', 'up'):
            self.driver.command({'cmd': 'theme_schedule', 'action': 'pointer', 'phase': phase,
                                 'x': x - ox, 'y': y - oy})
            self.settle()

    def scroll_tool_body(self, y):
        # The maintenance page keeps one scroll surface (#280); a tool block that
        # sits below the fold has to be scrolled into its clip rect first.
        self.driver.command({'cmd': 'settings_ui', 'action': 'scroll', 'y': max(0, int(y)),
                             'window': 'SettingsToolBody'})
        return self.settle()

    def ensure_visible(self, key, scroll=0):
        for _ in range(8):
            snapshot = self.settle()
            item = self.find(snapshot, key)
            _, top, _, bottom = item['bounds']
            _, clip_top, _, clip_bottom = item['clip']
            if top >= clip_top - 1 and bottom <= clip_bottom + 1:
                return snapshot
            if bottom > clip_bottom:
                scroll += (bottom - clip_bottom) + 32
            else:
                scroll = max(0, scroll - (clip_top - top) - 32)
            self.scroll_tool_body(scroll)
        raise AssertionError(f'{key} 没有滚进可视区')

    def click(self, key, x_fraction=0.5, y_fraction=0.5):
        item = self.find(self.wait(key, f'未出现可点击控件 {key}'), key)
        left, top, right, bottom = item['bounds']
        self._pointer(left + (right - left) * x_fraction, top + (bottom - top) * y_fraction)

    def type_text(self, value):
        self.driver.command({'cmd': 'info_edit_input', 'action': 'text', 'text': value})
        self.settle()


def run(args):
    import win32con
    import win32event
    import win32gui
    import win32process

    exe, root, out = args.exe.resolve(), args.isolation_root.resolve(), args.output.resolve()
    require(exe.is_file() and inside(exe, QA_ROOT), '仅接受 D:/Harken-QA 内的固定隔离包')
    require(inside(root, QA_ROOT) and inside(out, QA_ROOT), '隔离根与输出目录必须在 D:/Harken-QA 内')
    require(not out.exists(), '保留旧证据，请使用新的输出目录')
    runtime = root / 'profile/runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    require(not (runtime / 'qa_cmd.json').exists(), '另一条 QA 命令仍在运行')

    app_data = root / 'profile/Local/HarkenSearch'
    reports = app_data / 'scan-failure-reports'
    # A fresh fixture directory per run keeps every scan a real first ingest, so
    # the decoder runs on each file and no row is skipped as already indexed.
    fixtures = root / 'fixtures' / f'scan-failure-history-{uuid.uuid4().hex[:8]}'
    fixtures.mkdir(parents=True, exist_ok=False)
    for index in range(2):
        make_good_wav(fixtures / f'good-{index}.wav', hz=300 + index * 60)
    for index in range(3):
        make_corrupt_wav(fixtures / f'broken-{index}.wav')

    out.mkdir(parents=True)
    report = {'status': 'running', 'started_at': utc_now(), 'exe': str(exe),
              'exe_sha256': sha256(exe), 'isolation_root': str(root),
              'fixture': str(fixtures), 'report_directory': str(reports),
              'checks': [], 'screenshots': [], 'human_visual_acceptance': '未验收'}
    desktop = process = settings = None
    verification = {'identity_verified': False}

    def command(payload, timeout=30):
        return driver.command(payload, timeout=timeout)

    def start():
        nonlocal process
        process, pid = desktop.start(exe)
        identity = command({'cmd': 'magic_eq_identity'}, timeout=60)
        require(identity['pid'] == pid and Path(identity['exe_path']).resolve() == exe,
                f'启动身份不符：{identity}')
        require(Path(identity['isolation_root']).resolve() == root, '隔离根不符')
        wait_state(driver, lambda s: s['main_ui_ready'], '主界面未就绪', timeout=90)
        return identity

    def stop():
        nonlocal process
        if process is None:
            return
        if win32event.WaitForSingleObject(process, 0) == win32con.WAIT_TIMEOUT:
            state = command({'cmd': 'get_state'})
            if state['main_ui_ready'] and not state['new_db_dialog_open']:
                command({'cmd': 'info_edit_input', 'action': 'exit'})
            else:
                win32gui.PostMessage(verification['hwnd'], win32con.WM_CLOSE, 0, 0)
        require(win32event.WaitForSingleObject(process, 20000) == win32con.WAIT_OBJECT_0,
                '应用没有正常退出')
        require(win32process.GetExitCodeProcess(process) == 0, '应用退出码不是 0')
        process.Close()
        process = None

    def scan_state():
        return command({'cmd': 'scan_dialog_ui', 'action': 'state'})

    def report_files():
        if not reports.is_dir():
            return []
        return sorted(reports.glob('*.json'))

    def read_reports():
        found = []
        for path in report_files():
            try:
                found.append((path, json.loads(path.read_text(encoding='utf-8'))))
            except json.JSONDecodeError:
                continue
        return found

    driver = Driver(runtime, out)
    desktop = PrivateDesktop()
    try:
        identity = start()
        verification['hwnd'] = identity['hwnd']
        verification['identity_verified'] = True
        report['identity'] = identity

        state = command({'cmd': 'get_state'})
        if not state['db_path'] or state['new_db_dialog_open']:
            command({'cmd': 'info_edit_input', 'action': 'new_db_name',
                     'text': 'ScanFailureHistory-' + uuid.uuid4().hex[:6]})
            time.sleep(0.2)
            command({'cmd': 'info_edit_input', 'action': 'new_db_create'})
            state = wait_state(driver, lambda s: bool(s['db_path']) and not s['db_switch_in_progress']
                               and not s['new_db_dialog_open'], '建库未完成')
        require(inside(Path(state['db_path']), root), f'库不在隔离根内：{state["db_path"]}')
        report['library'] = state['db_path']
        rows_before = library_rows(state['db_path'])
        report['library_rows_before'] = rows_before

        # Waveform caching makes the scan decode every file, which is where a
        # damaged audio file actually fails.
        preexisting = {path.name for path in report_files()}
        started = command({'cmd': 'scan_folder', 'path': str(fixtures), 'recursive': True,
                           'cache_waveforms': True, 'remove_missing': False}, timeout=60)
        require(started.get('started'), f'扫描未启动：{started}')
        # Wait for the new task to become visible first: the previous result is
        # still projected for a frame or two, and reading it early would compare
        # the wrong scan.
        deadline = time.monotonic() + 60
        running = {}
        while time.monotonic() < deadline:
            running = scan_state()
            if running['is_scanning']:
                break
            time.sleep(0.05)
        require(running.get('is_scanning'), '扫描开始后没有进入扫描中状态')
        deadline = time.monotonic() + 180
        final = {}
        while time.monotonic() < deadline:
            final = scan_state()
            if not final['is_scanning'] and not final['completion_pending']:
                break
            time.sleep(0.15)
        require(not final['is_scanning'], '扫描没有在 180 秒内结束')
        require(str(fixtures).lower() in [str(path).lower() for path in final['last_folders']],
                f'完成状态不属于本次扫描目录：{final["last_folders"]}')
        report['scan_result'] = {key: final[key] for key in
                                 ('surface', 'phase', 'succeeded', 'failed', 'skipped')}
        require(final['failed'] == 3, f'应当有 3 个文件失败，实际 {final["failed"]}')
        capture(driver, out / '01-scan-result.png')
        report['screenshots'].append('01-scan-result.png')

        stored = read_reports()
        fresh_reports = [item for item in stored if item[0].name not in preexisting]
        require(len(fresh_reports) == 1,
                f'这次扫描应当只新增 1 份失败报告，实际 {[item[0].name for item in fresh_reports]}')
        path, document = fresh_reports[0]
        require(document['failed'] == 3, document)
        require(any(str(fixtures).replace('\\', '/').lower() == folder.replace('\\', '/').lower()
                    for folder in document['folders']), document['folders'])
        require(document['entries'], '报告里没有失败明细')
        require(document['finishedAtMs'] > 0, '报告没有完成时间')
        report['stored_report'] = {'file': path.name, 'failed': document['failed'],
                                   'folders': document['folders'],
                                   'entries': len(document['entries']),
                                   'messages': [entry['message'] for entry in document['entries']]}
        report['checks'].append({'case': 'failing-scan-writes-one-report', 'file': path.name})
        # Whatever the scan committed is the library state the report cleanup must
        # leave alone from here on.
        library_total = library_rows(report['library'])
        require(library_total > rows_before,
                f'扫描没有新增库内记录：{rows_before} → {library_total}')
        report['library_rows_after_scan'] = library_total

        # An expired report next to a fresh one: only the expired one may vanish.
        expired = dict(document)
        expired['finishedAtMs'] = document['finishedAtMs'] - 31 * DAY_MS
        expired_path = reports / 'expired-report.json'
        expired_path.write_text(json.dumps(expired, ensure_ascii=False), encoding='utf-8')
        report['expired_report'] = expired_path.name
        require(expired_path.is_file(), '过期的测试报告没有写入')

        stop()

        # ---- restart: the report must still be readable ----
        identity = start()
        verification['hwnd'] = identity['hwnd']
        state = command({'cmd': 'get_state'})
        require(str(Path(state['db_path'])) == report['library'], '重启后库不一致')
        require(library_rows(report['library']) == library_total, '重启后库内记录数发生变化')
        settings = SettingsUi(driver, identity['hwnd'])
        command({'cmd': 'ordinary_button_window', 'module': 'settings', 'action': 'open'})
        snapshot = settings.settle()
        require(snapshot['open'], '设置窗口没有打开')
        command({'cmd': 'settings_ui', 'action': 'resize', 'width': 1120, 'height': 800})
        settings.settle()
        settings.click('search')
        settings.type_text('数据库维护')
        settings.settle()
        # The search result only jumps to the row; the row's own button opens it.
        settings.click('result-maintenance')
        settings.settle()
        settings.click('maintenance')
        snapshot = settings.settle()
        require(snapshot['tool'] == 'maintenance', f'没有进入数据库维护：{snapshot["tool"]}')
        settings.ensure_visible('scan-failures-open')
        capture(driver, out / '02-maintenance.png')
        report['screenshots'].append('02-maintenance.png')

        settings.click('scan-failures-open')
        settings.wait('scan-failures-row-0', '失败记录弹窗里没有记录行')
        require(not expired_path.exists(), '过期的报告没有被清理')
        require(path.is_file(), '未过期的报告被误删')
        capture(driver, out / '03-report-list.png')
        report['screenshots'].append('03-report-list.png')
        report['checks'].append({'case': 'expired-report-pruned-fresh-report-kept',
                                 'expired_removed': True, 'fresh_kept': True})

        settings.click('scan-failures-row-0')
        settings.settle()
        capture(driver, out / '04-report-detail.png')
        report['screenshots'].append('04-report-detail.png')
        # Opening one failure row must explain the reason itself, with the real
        # sizes, instead of repeating the scanner's English note.
        frames = out / 'frames'
        frames.mkdir(parents=True, exist_ok=True)
        capture(driver, frames / 'expand-00.png')
        settings.click('scan-failures-entry-0')
        for index in range(1, 5):
            capture(driver, frames / f'expand-{index:02d}.png')
            time.sleep(0.06)
        settings.settle()
        detail_texts = {item['id']: item['text'] for item in settings.state()['rendered_texts']}
        report['detail_texts'] = detail_texts
        reason = detail_texts.get('scan-failures-detail-reason', '')
        require('56' in reason and '128' in reason,
                f'无可用音频的理由没有写出实际字节数与最小值：{reason!r}')
        require('Audio file too small to decode' not in json.dumps(detail_texts, ensure_ascii=False),
                f'展开明细仍然只有英文原始信息：{detail_texts!r}')
        require(detail_texts.get('scan-failures-detail-advice', '').strip(), '展开明细没有给出下一步')
        require(detail_texts.get('scan-failures-detail-path', '').startswith(('路径', 'Path', 'パス')),
                f'展开明细没有给出可读的文件路径：{detail_texts!r}')
        capture(driver, out / '05-report-detail-expanded.png')
        report['screenshots'].append('05-report-detail-expanded.png')
        report['checks'].append({'case': 'no-usable-audio-explains-size-and-next-step',
                                 'reason': reason})
        # Export: same serializer as the button, written inside the isolation root.
        export_dir = root / 'export'
        export_dir.mkdir(parents=True, exist_ok=True)
        export_path = export_dir / 'scan-failures.csv'
        if export_path.exists():
            export_path.unlink()
        exported = command({'cmd': 'settings_ui', 'action': 'scan_failures_export',
                            'id': Path(path).stem, 'path': str(export_path)})
        require(exported.get('ok'), f'导出没有写成：{exported}')
        csv_bytes = export_path.read_bytes()
        require(csv_bytes.startswith(b'\xef\xbb\xbf'), '导出的 CSV 没有 UTF-8 BOM，Excel 打开会乱码')
        csv_text = csv_bytes.decode('utf-8-sig')
        csv_rows = [row for row in csv_text.splitlines() if row.strip()]
        require(len(csv_rows) == 4, f'导出的 CSV 应当是表头 + 3 行失败明细，实际 {len(csv_rows)} 行')
        require(csv_rows[0].count(',') == 6, f'表头列数不是 7：{csv_rows[0]!r}')
        for row in csv_rows[1:]:
            require(str(fixtures) in row and 'broken-' in row,
                    f'导出的行没有带上失败文件与路径：{row!r}')
        report['export'] = {'file': export_path.name, 'bytes': len(csv_bytes),
                            'header': csv_rows[0], 'rows': len(csv_rows) - 1}
        report['checks'].append({'case': 'export-current-report-to-csv',
                                 'header': csv_rows[0], 'rows': len(csv_rows) - 1})
        capture(driver, out / '08-export-button.png')
        report['screenshots'].append('08-export-button.png')
        verify = settings.state()
        require(verify['imgui_errors'] == 0, f'ImGui 错误：{verify["imgui_log"][-400:]}')
        require(library_rows(report['library']) == library_total, '查看记录后库内记录数发生变化')
        report['checks'].append({'case': 'report-readable-after-restart-and-library-untouched',
                                 'library_rows': library_total})
        stop()
        report['status'] = 'passed'
    except Exception as error:  # evidence must record the real failure
        report['status'] = 'failed'
        report['error'] = f'{error}'
        report['traceback'] = traceback.format_exc()
        try:
            capture(driver, out / 'failure.png')
        except Exception:
            pass
    finally:
        try:
            stop()
        except Exception:
            pass
        desktop.close()
        report['finished_at'] = utc_now()
        save_json(out / 'result.json', report)
    print(json.dumps({key: report[key] for key in ('status', 'checks', 'screenshots', 'error')
                      if key in report}, ensure_ascii=False, indent=2))
    return 0 if report['status'] == 'passed' else 1


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--isolation-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    return run(parser.parse_args())


if __name__ == '__main__':
    sys.exit(main())
