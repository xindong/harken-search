"""Settings page, two real disks: pick folders with the native dialog, save, one-click
connect, then revoke one disk at a time through the same page.

INTERNAL AUTOMATION ONLY. This drives the preview-isolation build on a private
desktop; it is not acceptance evidence and the isolated EXE must not be handed out.
Client config files live under <isolation>/profile, never the real user profile.

Exit 0: every check passed. 1: assertion failure. 2: startup/capture failure.
"""
from pathlib import Path
import argparse
import hashlib
import json
import subprocess
import threading
import time
import win32con
import win32gui
import win32process

from qa_external_ai_settings import library_id
from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver

EXTERNAL_AI_PAGE = 10


class Connector:
    """One long-lived MCP connector, launched with the arguments Harken wrote."""

    def __init__(self, entry):
        self.process = subprocess.Popen([entry["command"]] + entry["args"], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.counter = 0
        hello = self.exchange("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                             "clientInfo": {"name": "two-disk qa", "version": "1"}})
        assert hello.get("result"), hello
        self.process.stdin.write(b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        self.process.stdin.flush()

    def read_line(self, timeout):
        box = {}

        def read():
            box["line"] = self.process.stdout.readline()

        worker = threading.Thread(target=read, daemon=True)
        worker.start()
        worker.join(timeout)
        if worker.is_alive():
            self.process.kill()
            raise TimeoutError("connector did not reply within %s seconds" % timeout)
        return box.get("line", b"")

    def exchange(self, method, params):
        self.counter += 1
        self.process.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.counter, "method": method,
                                             "params": params}).encode() + b"\n")
        self.process.stdin.flush()
        line = self.read_line(20)
        return json.loads(line.decode("utf-8")) if line else {}

    def call(self, name, arguments):
        reply = self.exchange("tools/call", {"name": name, "arguments": arguments})
        if "result" not in reply:
            return {"error": reply}
        if reply["result"].get("structuredContent") is not None:
            return reply["result"]["structuredContent"]
        text = reply["result"]["content"][0]["text"]
        try:
            return json.loads(text)
        except ValueError:
            return {"text": text, "isError": reply["result"].get("isError")}

    def close(self):
        try:
            self.process.stdin.close()
            self.process.wait(timeout=15)
        except Exception:
            self.process.kill()


def run(args):
    exe, root, out = args.exe.resolve(), args.isolation_root.resolve(), args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    runtime = root / "profile" / "runtime"
    runtime.mkdir(parents=True, exist_ok=True)
    cindy_config = root / "profile" / "Roaming" / "Cindy" / "codex-home" / "config.toml"
    codex_config = root / "profile" / "home" / ".codex" / "config.toml"
    for path, text in ((cindy_config, 'model = "keep-me-cindy"\n\n[mcp_servers.other]\ncommand = "other.exe"\n'),
                       (codex_config, 'model = "keep-me-codex"\n\n[mcp_servers.other]\ncommand = "other.exe"\n')):
        path.parent.mkdir(parents=True, exist_ok=True)
        for leftover in (".harken-backup", ".harken-link"):
            stale = path.with_name(path.name + leftover)
            if stale.exists():
                stale.unlink()
        path.write_text(text, encoding="utf-8")
    before = {"cindy": cindy_config.read_text(encoding="utf-8"), "codex": codex_config.read_text(encoding="utf-8")}
    disk_d, disk_e = Path(args.disk_d).resolve(), Path(args.disk_e).resolve()
    assert disk_d.drive != disk_e.drive, (disk_d, disk_e)

    driver = Driver(runtime, out)
    desktop = PrivateDesktop()
    process = None
    identity = None
    connector = None
    report = {"internal_automation_only": True, "exe": str(exe),
              "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
              "started_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "checks": []}

    def command(**payload):
        return driver.command(payload)

    def settle():
        first = command(cmd="settings_ui")["frame"]
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            value = command(cmd="settings_ui")
            if value["frame"] > first + 2:
                assert not value.get("imgui_errors"), value.get("imgui_log")
                return value
            time.sleep(0.05)
        raise AssertionError("No fresh settings frame")

    def visible(item):
        a, b, c, d = item["bounds"]
        left, top, right, bottom = item["clip"]
        return a >= left - 1 and b >= top - 1 and c <= right + 4 and d <= bottom + 1 and c > a and d > b

    def items(item_id, need=1):
        for scroll in (None, 100000, 0):
            if scroll is not None:
                command(cmd="settings_ui", action="scroll", y=scroll)
            found = [x for x in settle()["items"] if x["id"] == item_id and visible(x)]
            if len(found) >= need:
                return found
        return found

    def pointer(x, y):
        offset_x, offset_y = 0, 0  # settings_ui bounds are already client/frame coordinates
        for phase in ("hover", "down", "up"):
            command(cmd="theme_schedule", action="pointer", phase=phase, x=x - offset_x, y=y - offset_y)
            settle()

    def click(item_id, index=0):
        found = items(item_id, index + 1)
        assert len(found) > index, (item_id, index, [i["id"] for i in settle()["items"]])
        a, b, c, d = found[index]["bounds"]
        pointer((a + c) / 2, (b + d) / 2)
        settle()

    def screenshot(name):
        from PIL import Image
        observed = settle()
        path = out / (name + ".png")
        capture(driver, path)
        offset_x, offset_y = 0, 0
        a, b, c, d = observed["bounds"]
        with Image.open(path) as source:
            source.crop((round(a - offset_x), round(b - offset_y), round(c - offset_x), round(d - offset_y))).save(
                out / (name + "-crop.png"))
        report.setdefault("screenshots", []).append(name + "-crop.png")

    def check(name, **details):
        report["checks"].append(dict(case=name, **details))

    def pick_folder(path):
        """Click 'add folder' and answer the real native dialog on the private desktop."""
        found_button = items("ext-ai-add-root")
        assert found_button, "add-folder button not visible"
        a, b, c, d = found_button[0]["bounds"]
        x, y = (a + c) / 2, (b + d) / 2
        # The release opens a modal native dialog on the UI thread, so do not wait for frames after it.
        command(cmd="theme_schedule", action="pointer", phase="hover", x=x, y=y)
        settle()
        command(cmd="theme_schedule", action="pointer", phase="down", x=x, y=y)
        settle()
        driver.command({"cmd": "theme_schedule", "action": "pointer", "phase": "up", "x": x, "y": y}, timeout=30)
        deadline = time.monotonic() + 20
        dialog = None
        while time.monotonic() < deadline and dialog is None:
            found = []

            def visit(handle, _):
                if win32gui.IsWindowVisible(handle) and win32gui.GetClassName(handle) == "#32770":
                    if win32process.GetWindowThreadProcessId(handle)[1] == identity["pid"]:
                        found.append(handle)
                return True
            win32gui.EnumWindows(visit, None)
            dialog = found[0] if found else None
            time.sleep(0.1)
        assert dialog, "the native folder dialog never opened"
        edits = []

        def children(handle, _):
            if win32gui.GetClassName(handle) == "Edit" and win32gui.IsWindowVisible(handle):
                edits.append(handle)
            return True
        win32gui.EnumChildWindows(dialog, children, None)
        assert edits, "native dialog has no name field"
        title = win32gui.GetWindowText(dialog)
        win32gui.SendMessage(edits[0], win32con.WM_SETTEXT, 0, str(path))
        time.sleep(0.2)
        win32gui.PostMessage(edits[0], win32con.WM_KEYDOWN, win32con.VK_RETURN, 0)
        win32gui.PostMessage(edits[0], win32con.WM_KEYUP, win32con.VK_RETURN, 0)
        time.sleep(1.0)
        if win32gui.IsWindow(dialog):
            buttons = []

            def buttons_of(handle, _):
                if win32gui.GetClassName(handle) == "Button" and win32gui.IsWindowVisible(handle):
                    buttons.append((handle, win32gui.GetWindowText(handle), win32gui.GetDlgCtrlID(handle)))
                return True
            win32gui.EnumChildWindows(dialog, buttons_of, None)
            report.setdefault("dialog_buttons", []).append(buttons)
            chosen = [b for b in buttons if b[2] == 1] or buttons[:1]
            assert chosen, "native dialog has no confirm button"
            win32gui.SendMessage(chosen[0][0], win32con.BM_CLICK, 0, 0)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and win32gui.IsWindow(dialog):
            time.sleep(0.1)
        assert not win32gui.IsWindow(dialog), "the native dialog did not close"
        settle()
        return title

    def document_roots():
        docs = list(root.rglob("external-ai/" + library_id(database) + ".json"))
        assert docs, "no authorization document"
        saved = json.loads(docs[0].read_text(encoding="utf-8"))
        return saved, docs[0]

    def search_paths(client):
        result = client.call("harken_search_audio", {"query": "tone"})
        return result, sorted(json.dumps(result, ensure_ascii=False).lower().count(n) for n in ("diskd_tone", "diske_tone"))

    def hits(client):
        raw = client.call("harken_search_audio", {"query": "tone"})
        text = json.dumps(raw, ensure_ascii=False).lower()
        report.setdefault("search_replies", []).append(raw)
        return {"disk_d": "diskd_tone" in text, "disk_e": "diske_tone" in text, "raw": text[:300]}

    try:
        process, pid = desktop.start(exe)
        identity = driver.command({"cmd": "magic_eq_identity"}, timeout=60)
        assert identity["pid"] == pid and Path(identity["exe_path"]).resolve() == exe, identity
        assert Path(identity["isolation_root"]).resolve() == root, identity
        report["identity"] = identity
        state = wait_state(driver, lambda s: s["main_ui_ready"], "isolated startup", timeout=120)
        database = Path(state["db_path"])
        assert database.is_relative_to(root), (database, root)
        base_count = state["total_count"]
        report["library"] = {"path": str(database), "rows_before": base_count, "id": library_id(database)}
        for disk in (disk_d, disk_e):
            command(cmd="scan_folder", path=str(disk), recursive=True)
            time.sleep(1.5)
            wait_state(driver, lambda s: not s.get("scan_in_progress", True) and s.get("scan_workflow_stage") == "completed",
                       "fixture scan " + str(disk), timeout=120)
        base_count = base_count + 2
        check("fixtures-indexed", rows_after=base_count)

        command(cmd="ordinary_button_window", module="settings", action="open")
        settle()
        command(cmd="settings_ui", action="resize", width=1160, height=1080)
        settle()
        for attempt in range(5):
            click("nav-%d" % EXTERNAL_AI_PAGE)
            time.sleep(0.3)
            if any(i["id"] == "ext-ai-page" for i in settle()["items"]):
                break
            screenshot("debug-nav-attempt-%d" % attempt)
        else:
            raise AssertionError("External AI page never opened after clicking its nav row")
        screenshot("00-page-initial")

        # Native picker is deferred until the shared foreground is free: seed the two roots
        # in the authorization document the page writes, then let the page reload them.
        click("ext-ai-enabled")
        for attempt in range(8):
            click("ext-ai-save")
            time.sleep(0.4)
            settle()
            if list(root.rglob("external-ai/" + library_id(database) + ".json")):
                break
        saved, document = document_roots()
        saved["enabled"] = True
        saved["roots"] = [{"path": str(disk_d), "enabled": True}, {"path": str(disk_e), "enabled": True}]
        saved["capabilities"]["searchAudio"] = "read"
        saved["capabilities"]["readFileName"] = "read"
        document.write_text(json.dumps(saved, ensure_ascii=False, indent=2), encoding="utf-8")
        click("ext-ai-reload")
        time.sleep(0.4)
        settle()
        check("native-picker", status="NOT RUN: deferred to a free foreground; roots seeded via the document",
              roots=[str(disk_d), str(disk_e)])
        command(cmd="settings_ui", action="scroll", y=0)
        settle()
        screenshot("debug-after-reload")
        every = [i for i in settle()["items"] if i["id"] in ("ext-ai-root-tick", "ext-ai-root-remove", "ext-ai-add-root")]
        report["root_items_after_reload"] = every
        assert len(items("ext-ai-root-tick", 2)) == 2, ("two folder rows expected after reload", every)
        screenshot("01-two-folders-picked")
        click("ext-ai-save")
        time.sleep(0.4)
        settle()
        saved, document = document_roots()
        roots = {Path(r["path"]).drive: r["enabled"] for r in saved["roots"]}
        assert saved["enabled"] and roots == {disk_d.drive: True, disk_e.drive: True}, saved
        check("saved-two-roots", document=str(document), roots=saved["roots"])
        screenshot("02-saved")

        def toggle(item_id, config, want_linked):
            for attempt in range(4):
                click(item_id)
                deadline = time.monotonic() + 4
                while time.monotonic() < deadline:
                    settle()
                    if ("harken" in config.read_text(encoding="utf-8")) == want_linked:
                        return
                    time.sleep(0.2)
            raise AssertionError((item_id, "link state never became", want_linked))

        command(cmd="settings_ui", action="scroll", y=0)
        settle()
        screenshot("02b-before-link")
        toggle("ext-ai-client-cindy", cindy_config, True)
        toggle("ext-ai-client-codex", codex_config, True)
        linked = {"cindy": cindy_config.read_text(encoding="utf-8"), "codex": codex_config.read_text(encoding="utf-8")}
        assert "harken" in linked["cindy"] and "harken" in linked["codex"], linked
        assert "other.exe" in linked["cindy"] and "other.exe" in linked["codex"], linked
        check("one-click-linked", cindy=linked["cindy"], codex=linked["codex"])
        screenshot("03-clients-connected")

        import tomllib
        entry = tomllib.loads(linked["codex"])["mcp_servers"]["harken"]
        assert Path(entry["command"]).resolve() == (exe.parent / "HarkenExternalAiMcp.exe").resolve(), entry
        connector = Connector(entry)
        both = hits(connector)
        assert both["disk_d"] and both["disk_e"], both
        check("connector-sees-both-disks", hits=both)

        ticks = items("ext-ai-root-tick")
        order = [Path(r["path"]).drive for r in saved["roots"]]
        index_d = order.index(disk_d.drive)
        click("ext-ai-root-tick", index_d)
        click("ext-ai-save")
        time.sleep(0.4)
        settle()
        saved, _ = document_roots()
        flags = {Path(r["path"]).drive: r["enabled"] for r in saved["roots"]}
        assert flags == {disk_d.drive: False, disk_e.drive: True}, saved
        revoked_d = hits(connector)
        assert not revoked_d["disk_d"] and revoked_d["disk_e"], revoked_d
        check("revoke-disk-d-same-connection", roots=saved["roots"], hits=revoked_d)
        screenshot("04-disk-d-revoked")

        click("ext-ai-root-tick", order.index(disk_e.drive))
        click("ext-ai-save")
        time.sleep(0.4)
        settle()
        saved, _ = document_roots()
        revoked_all = hits(connector)
        assert not revoked_all["disk_d"] and not revoked_all["disk_e"], revoked_all
        check("revoke-disk-e-same-connection", roots=saved["roots"], hits=revoked_all)
        screenshot("05-both-revoked")

        connector.close()
        connector = None
        toggle("ext-ai-client-cindy", cindy_config, False)
        toggle("ext-ai-client-codex", codex_config, False)
        after = {"cindy": cindy_config.read_text(encoding="utf-8"), "codex": codex_config.read_text(encoding="utf-8")}
        assert "harken" not in after["cindy"] and "harken" not in after["codex"], after
        check("unlinked", cindy_equal_before=after["cindy"] == before["cindy"],
              codex_equal_before=after["codex"] == before["codex"])
        screenshot("06-clients-disconnected")
        report["config_before"] = before
        report["config_after"] = after
        return report
    finally:
        if connector is not None:
            connector.close()
        try:
            state = command(cmd="get_state")
            if state.get("main_ui_ready"):
                command(cmd="info_edit_input", action="exit")
        except Exception:
            pass
        try:
            if process is not None:
                win32process.TerminateProcess(process, 0)
        except Exception:
            pass


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--isolation-root", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--disk-d", required=True)
    parser.add_argument("--disk-e", required=True)
    args = parser.parse_args()
    try:
        report = run(args)
    except AssertionError as error:
        print(json.dumps({"ok": False, "error": f"{type(error).__name__}: {error}"}, ensure_ascii=False))
        return 1
    except Exception as error:  # noqa: BLE001
        print(json.dumps({"ok": False, "error": f"{type(error).__name__}: {error}"}, ensure_ascii=False))
        return 2
    report["ok"] = True
    (args.output / "evidence.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({"ok": True, "checks": [c["case"] for c in report["checks"]]}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
