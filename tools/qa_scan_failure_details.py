"""Run real scan pause/revoke/empty/similarity workflows on a private desktop.

Requires the same pinned isolation EXE and dependencies as qa_scan_dialog_simple.
All newly created libraries/audio stay below the pinned root. Existing QA data
is retained. No fabricated app states, shared mouse or installed process access.
"""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import time
import traceback
import uuid
import wave

from qa_required_library_setup import PrivateDesktop, capture
from qa_transport_themes import Driver
from qa_scan_dialog_simple import Smoke, require, inside, path_key, sha256, save_json, utc_now, make_wavs


def run(args):
    import win32con, win32event, win32process, win32gui
    exe, root, out = args.exe.resolve(), args.isolation_root.resolve(), args.output.resolve()
    require(exe.is_file() and inside(root, Path('D:/Harken-QA')) and inside(out, Path('D:/Harken-QA')), '仅接受本机 QA 根目录内的固定隔离包')
    require(not out.exists(), '保留旧证据，请使用新输出目录')
    runtime = root / 'profile/runtime'
    require(not (runtime/'qa_cmd.json').exists() and not (runtime/'qa_scan_dialog_simple.lock').exists(), '另一条 QA 命令仍在运行')
    out.mkdir(parents=True)
    runtime.mkdir(parents=True, exist_ok=True)
    report = {'status':'running','started_at':utc_now(),'exe':str(exe),'exe_sha256':sha256(exe),
              'checks':[], 'human_visual_acceptance':'未验收',
              'not_covered':['网络失联、真实磁盘故障、撤销失败和拖入通知尚未做实机故障注入',
                             '未用此脚本证明每个瞬时阶段都已截图']}
    verified = False
    desktop = process = ui = None
    process_exited = True  # No process exists until start() returns our handle.
    lock = runtime / 'qa_scan_dialog_simple.lock'
    lock_contents = json.dumps({'helper_pid':os.getpid(), 'output':str(out), 'owner':uuid.uuid4().hex})
    lock_identity = None
    lock_written = False
    # Same atomic create as smoke QA: an exists() preflight is not ownership.
    # Failure here must never enter the owner's cleanup or remove another lock.
    lock_file = lock.open('x', encoding='utf-8')
    try:
        with lock_file:
            lock_identity = os.fstat(lock_file.fileno())
            lock_file.write(lock_contents)
            lock_file.flush()
            lock_written = True
        driver = Driver(runtime, out)
        desktop = PrivateDesktop()
        process, pid = desktop.start(exe)
        process_exited = False
        ui = Smoke(driver, root, out, 180)
        identity = driver.command({'cmd':'magic_eq_identity'}, timeout=60)
        require(identity['pid'] == pid and path_key(identity['exe_path']) == path_key(exe)
                and path_key(identity['isolation_root']) == path_key(root), '启动身份不符')
        verified = True
        report['identity'] = identity
        ui.wait(lambda s:s['main_ui_ready'] and not s['db_switch_in_progress'], '等待主界面', 60,
                lambda:driver.command({'cmd':'get_state'}))

        def new_library(label):
            state = driver.command({'cmd':'get_state'})
            if not state['new_db_dialog_open']:
                driver.command({'cmd':'info_edit_input','action':'new_db_dialog'})
                ui.wait(lambda s:s['new_db_dialog_open'], '打开新建库', 15, lambda:driver.command({'cmd':'get_state'}))
            name = 'ScanDialogQA-' + label + '-' + uuid.uuid4().hex[:8]
            driver.command({'cmd':'info_edit_input','action':'new_db_name','text':name})
            driver.command({'cmd':'info_edit_input','action':'new_db_create'})
            state = ui.wait(lambda s:bool(s['db_path']) and not s['db_switch_in_progress'] and not s['new_db_dialog_open'],
                            '创建独立测试库', 40, lambda:driver.command({'cmd':'get_state'}))
            database = Path(state['db_path']).resolve()
            require(inside(database,root/'profile') and database.parent.name == name, '新库身份不符')
            require(not ui.rows(database), '新库不是空库')
            driver.command({'cmd':'scan_dialog_ui','action':'theme','theme':0})
            return database

        def remember(name, state, image=None):
            report['checks'].append({'name':name,'state':state,'image':image})
            save_json(out/'report.json',report)
            print(name + ' 通过', flush=True)

        def result(phase):
            # A new result label can be published one frame before the modal
            # joins the observed active-window list. Wait for its real bounds.
            state = ui.wait(lambda s:s['surface']=='result' and ui.target(s,'scan.result.done','##ScanResult') is not None, '等待结果 '+phase)
            require(state['phase']==phase and not state['is_scanning'] and not state['completion_pending'], '结果类型错误 '+str(state))
            require(ui.target(state,'scan.metrics.elapsed','##ScanResult') is not None, '结果页没有直接显示总用时')
            require(state['metrics']['elapsed_ms'] >= 0, '实际扫描总用时无效')
            time.sleep(.35)
            require(ui.state()['metrics']['elapsed_ms']==state['metrics']['elapsed_ms'], '结果页的总用时仍在增长')
            return state

        def done():
            ui.click('scan.result.done','##ScanResult')
            ui.wait(lambda s:s['surface']=='setup' and not ui.has(s,'scan.result.done'), '关闭结果')

        fixtures = root / ('scan-failure-details-' + uuid.uuid4().hex[:10])

        def failing_scan(label, good, bad):
            database = new_library(label)
            folder = fixtures / label
            make_wavs(folder, good)
            for n in range(bad):
                (folder / ('bad-%04d.wav' % n)).write_bytes(b'')
            ui.setup([folder]); ui.click('scan.dialog.start')
            state = result('partial')
            require(state['succeeded'] == good and state['failed'] == bad, '失败计数不符 ' + str(state))
            return state

        def dialog_texts(state):
            return {item['id']: item['text'] for item in state.get('scan_dialog_texts') or []}

        def open_and_return(label, expect_failed, expand=False, expect_unavailable=False):
            # The result page states the failure count and the plain-language
            # reason per category before the details are opened.
            ui.shot(label + '-result', 'scan.result.failures', '##ScanResult')
            ui.click('scan.result.failures', '##ScanResult')
            state = ui.wait(lambda s: ui.target(s, 'scan.failures.back', '##ScanFailureDetails') is not None, '失败明细已打开')
            require(state['imgui_errors'] == 0, '界面报错 ' + str(state['imgui_debug_log']))
            if expect_unavailable:
                # The message must be the rendered text of this frame, not just
                # a screenshot of any non-empty dialog.
                time.sleep(.2)
                state = ui.state()
                unavailable = dialog_texts(state).get('scan.failures.unavailable', '')
                require('没有可读取的失败文件记录' in unavailable, '无明细提示没有实际显示：' + repr(unavailable))
            if expand:
                # The row label names the plain-language reason; expanding it
                # shows the recorded condition (size, system detail, path).
                ui.click('scan.failures.error.0', '##ScanFailureDetails')
                time.sleep(.4)
                state = ui.state()
                require(state['imgui_errors'] == 0, '展开失败明细后界面报错 ' + str(state['imgui_debug_log']))
                rendered = dialog_texts(state)
                reason = rendered.get('scan.failures.reason.0', '')
                require('0 字节' in reason and '128' in reason, '展开行没有写出具体条件：' + repr(rendered))
                require(rendered.get('scan.failures.path.0', '').startswith(('路径', 'Path', 'パス')),
                        '展开行没有可读的文件路径：' + repr(rendered))
            shot = ui.shot(label + '-details', 'scan.failures.back', '##ScanFailureDetails')
            if expand:
                ui.click('scan.failures.error.0', '##ScanFailureDetails')
                time.sleep(.2)
            ui.click('scan.failures.back', '##ScanFailureDetails')
            back = ui.wait(lambda s: s['surface'] == 'result' and ui.target(s, 'scan.result.done', '##ScanResult') is not None
                           and ui.target(s, 'scan.failures.back', '##ScanFailureDetails') is None, '已返回结果页')
            require(back['failed'] == expect_failed, '返回后失败计数变化')
            return state, shot

        state = failing_scan('one', 3, 1)
        opened, shot = open_and_return('one', 1, expand=True)
        remember('one-failure-opens-and-returns-with-condition', opened, shot)
        done()


        state = failing_scan('many', 5, 221)
        opened, shot = open_and_return('many', 221, expand=True)
        remember('221-failures-open-and-return', opened, shot)
        # Same finished scan: unreadable per-file records. Counts must survive.
        require(driver.command({'cmd': 'scan_dialog_ui', 'action': 'drop_failure_details'})['ok'], '无法注入无明细')
        opened, shot = open_and_return('no-details', 221, expect_unavailable=True)
        remember('no-readable-details-shows-message-and-returns', opened, shot)
        done()

        report['status']='passed'
    except BaseException as error:
        report.update(status='failed',error=str(error),traceback=traceback.format_exc())
        if ui is not None: report['last_observed'] = ui.last
        if verified:
            try: capture(driver,out/'failure-diagnostic.png')
            except Exception as capture_error: report['capture_error']=str(capture_error)
        if not isinstance(error, Exception):
            raise  # Keep Ctrl+C/SystemExit semantics; finally still owns cleanup.
    finally:
        try:
            if process is not None:
                wait_result = win32event.WaitForSingleObject(process,0)
                if wait_result == win32con.WAIT_TIMEOUT:
                    if verified:
                        try: driver.command({'cmd':'info_edit_input','action':'exit'},timeout=10)
                        except Exception as error: report['exit_command_error'] = str(error)
                    wait_result = win32event.WaitForSingleObject(process,15000)
                    if wait_result == win32con.WAIT_TIMEOUT:
                        # Only the handle returned by our private-desktop launch.
                        win32process.TerminateProcess(process,1)
                        report.update(status='failed',forced_private_exit=True)
                        wait_result = win32event.WaitForSingleObject(process,5000)
                require(wait_result == win32con.WAIT_OBJECT_0, '私有 QA 进程未确认退出，保留锁和隔离现场')
                process_exited = True
                report['exit_code']=win32process.GetExitCodeProcess(process)
                require(report['exit_code']==0, '程序退出失败')
            require(sha256(exe)==report['exe_sha256'],'测试期间 EXE 被替换')
        except Exception as error: report.update(status='failed',exit_error=str(error))
        finally:
            # A handle/desktop cleanup failure must not skip the other cleanup,
            # nor confuse "handle closed" with "process exit confirmed".
            if process is not None:
                try: process.Close()
                except Exception as error: report.update(status='failed',handle_close_error=str(error))
            if desktop is not None:
                try: desktop.close()
                except Exception as error: report.update(status='failed',desktop_close_error=str(error))
            try:
                if process_exited:
                    require(lock_identity is not None
                            and os.path.samestat(lock_identity, lock.stat(follow_symlinks=False))
                            and (not lock_written or lock.read_text(encoding='utf-8') == lock_contents),
                            '锁的归属已变化，保留锁，不删除其他运行的锁')
                    lock.unlink()
                else:
                    report['lock_retained'] = str(lock)
            except Exception as error: report.update(status='failed',lock_cleanup_error=str(error))
            report['finished_at']=utc_now()
            save_json(out/'report.json',report)
    print(json.dumps({'status':report['status'],'report':str(out/'report.json')},ensure_ascii=False),flush=True)
    return 0 if report['status']=='passed' else 1


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    for option in ('exe','isolation-root','output'): parser.add_argument('--'+option,type=Path,required=True)
    raise SystemExit(run(parser.parse_args()))
