"""One command closes a card, stops at the first missing item, and resumes there."""
import contextlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

from tools import card_closeout as closeout


CARD = "REQ-20261228-SAMPLE"
BRANCH = "feature/" + CARD
ARCHIVED_AT = "2026-12-28T09:30:00.000Z"
PASSED, RUNNING = ("COMPLETED", "SUCCESS"), ("IN_PROGRESS", None)
PYTHON = '"' + sys.executable + '"'
# Git asks this instead of ssh, so the real GitHub address reaches a local bare repository.
FAKE_SSH = """f() {{ verb="${{2%% *}}"; git "${{verb#git-}}" "{origin}"; }}; f"""


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True, text=True, encoding="utf-8").stdout.strip()


class GitHub:
    """The pull request side: real merges in the bare origin, answers shaped like gh prints them."""

    def __init__(self, origin, base, head):
        self.origin, self.tested_base, self.head = origin, base, head
        self.state, self.merge_commit = "OPEN", None
        self.threads, self.files = [], ["tools/sample.py"]
        self.builds, self.run_ids = PASSED, [11, 12, 13]
        self.earlier_failure = False
        self.offline, self.offline_after = False, None
        self.actions = []

    def base(self):
        return git(self.origin, "rev-parse", "qa/current")

    def merge_into_base(self, subject, *parents):
        links = [part for parent in parents for part in ("-p", parent)]
        merged = git(self.origin, "commit-tree", parents[-1] + "^{tree}", *links, "-m", subject)
        git(self.origin, "update-ref", "refs/heads/qa/current", merged)
        return merged

    def __call__(self, *args):
        if self.offline:
            self.offline = False
            raise closeout.gate.QueryFailed("gh 退出码 1：error connecting to api.github.com")
        if args[0] == "pr":
            action = args[1]
            self.actions.append(action)
            if action == "merge":
                assert args[args.index("--match-head-commit") + 1] == self.head and "--merge" in args and "--admin" not in args
                self.merge_commit = self.merge_into_base(args[args.index("--subject") + 1], self.base(), self.head)
            self.state = {"merge": "MERGED", "close": "CLOSED", "reopen": "OPEN"}[action]
            if action == self.offline_after:
                self.offline, self.offline_after = True, None
            return ""
        path = args[1]
        if path == "graphql":
            return json.dumps({"data": {"repository": {"pullRequest": self.pull_request()}}})
        if path.endswith("/git/ref/heads/qa/current"):
            return json.dumps({"object": {"sha": self.base()}})
        if path.endswith("/logs"):
            return f"HEAD is now at 1234567 Merge {self.head} into {self.tested_base}\n"
        if "/check-runs?" in path:
            runs = [{"name": closeout.CHECKS[2], "conclusion": "failure", "html_url": "https://example.invalid/flaky"}] if self.earlier_failure else []
            return json.dumps({"total_count": len(runs), "check_runs": runs})
        if "/files" in path:
            return "\n".join(self.files) + "\n"
        raise AssertionError("unexpected gh call: " + repr(args))

    def pull_request(self):
        return {
            "number": 7, "url": "https://example.invalid/pull/7", "title": CARD + "：示例改动", "body": "改了什么、怎么验的。",
            "state": self.state, "isDraft": False, "createdAt": "2026-12-28T00:00:00Z", "headRefOid": self.head,
            "headRefName": BRANCH, "baseRefName": "qa/current", "mergeable": "MERGEABLE",
            "mergeCommit": self.merge_commit and {"oid": self.merge_commit},
            "reviewThreads": {"totalCount": len(self.threads), "nodes": [{"isResolved": resolved} for resolved in self.threads]},
            "reviews": {"nodes": [{"commit": {"checkSuites": {"nodes": [
                {"status": "COMPLETED", "conclusion": "SUCCESS", "app": {"slug": "greptile-apps"}}]}}}]},
            "head": {"nodes": [{"commit": {"oid": self.head, "statusCheckRollup": {"contexts": {"totalCount": 3, "nodes": [
                {"__typename": "CheckRun", "databaseId": number, "name": name, "status": status, "conclusion": conclusion,
                 "checkSuite": {"workflowRun": {"event": "pull_request"}}}
                for number, name, (status, conclusion) in zip(self.run_ids, closeout.CHECKS, [PASSED, self.builds, self.builds])]}}}}]},
        }


class Board(ThreadingHTTPServer):
    """One card behind the real routes, refusing the same things the service refuses."""

    def __init__(self, candidate, worktree):
        super().__init__(("127.0.0.1", 0), BoardHandler)
        self.revision, self.stage, self.archived, self.category = 20, "awaiting_merge", False, "requirement"
        self.session = {
            "id": "session-owner", "revision": 1, "status": "active", "actorLabel": "开发会话", "lastHeartbeatAt": "2026-12-28T01:00:00Z",
            "branchName": BRANCH, "workspacePath": str(worktree),
        }
        self.earlier_sessions = []
        self.attachments = {"attachment-report": ("report.html", b"<html>ok</html>")}
        self.receipt = {
            "method": "ai", "result": "passed", "candidateSha": candidate, "packagePath": "package.zip", "packageSha256": "e" * 64,
            "evidenceAttachmentId": "attachment-report", "confirmedAt": "2026-12-28T01:00:00Z", "qaRevision": 13,
        }
        self.acceptance_state = "current"
        self.pull_request = {"number": 7, "url": "https://example.invalid/pull/7", "state": "open", "headSha": candidate, "ciStatus": "passed"}
        self.notes, self.writes, self.completion = [], [], None
        self.moves_on = False  # the board refreshes the pull request itself just before the next write
        self.fail_once = {}  # action -> (status, message, whether the write still lands)

    def worked_in(self, path, branch=BRANCH):
        """An earlier session of this card, already ended, that was registered in another directory."""
        self.earlier_sessions.append({**self.session, "id": f"session-{len(self.earlier_sessions)}", "status": "ended",
                                      "branchName": branch, "workspacePath": path and str(path)})

    def card(self):
        shown = self.session if self.session["status"] == "active" else None  # a stale session still occupies the card but is not shown
        return {
            "id": CARD, "category": self.category, "stage": self.stage, "archived": self.archived, "revision": self.revision,
            "archivedAt": ARCHIVED_AT if self.archived else None,
            "preMergeAcceptance": self.receipt, "acceptanceState": "superseded" if self.stage == "done" else self.acceptance_state,
            "pullRequest": self.pull_request, "activeSessionId": shown and shown["id"], "activeSessions": [shown] if shown else [],
        }

    def write(self, action, raw):
        if action == "heartbeat":
            assert json.loads(raw)["expectedRevision"] == self.session["revision"] and self.session["status"] != "ended"
            self.session.update(status="active", revision=self.session["revision"] + 1)
            return 200, {}
        if action == "attachments":
            body = {name.decode(): value.decode() for name, value in re.findall(rb'name="(\w+)"\r\n\r\n(.*?)\r\n--', raw, re.S)}
            body["content"] = re.search(rb'name="file";.*?\r\n\r\n(.*)\r\n--', raw, re.S).group(1)
        else:
            body = json.loads(raw)
        if self.moves_on:
            self.moves_on, self.revision = False, self.revision + 1
        if int(body.pop("expectedRevision")) != self.revision:
            return 409, {"error": {"code": "revision_conflict", "message": f"current revision {self.revision}"}}
        assert len(body.pop("idempotencyKey")) >= 8
        answer = getattr(self, "on_" + action.replace("-", "_"))(**body)
        if isinstance(answer, tuple):
            status, code, message = answer
            return status, {"error": {"code": code, "message": message}}
        self.revision += 1
        self.writes.append(action)
        return 200, answer or {}

    def on_sessions(self, id, workItemId, actorKind, actorLabel, isolationMode, branchName, workspacePath=None):
        assert workItemId == CARD and actorKind == "ai" and isolationMode in {"branch", "worktree"}
        if self.session["status"] != "ended":
            return 409, "occupancy_conflict", "work item already occupied by active session " + self.session["id"]
        self.earlier_sessions.append(self.session)
        self.session = {**self.session, "id": id, "revision": 1, "status": "active", "actorLabel": actorLabel, "branchName": branchName, "workspacePath": workspacePath}

    def on_attachments(self, role, mediaKind, displayName, sessionId, content):
        assert (role, mediaKind) == ("evidence", "file")
        if (sessionId, self.session["status"]) != (self.session["id"], "active"):
            return 409, "session_not_current", "session no longer owns the card: " + sessionId
        key = f"attachment-{len(self.attachments)}"
        self.attachments[key] = displayName, content
        return {"attachment": {"id": key}}

    def on_pull_request(self, pullRequest):
        self.pull_request = pullRequest

    def on_context_notes(self, text, authorKind, authorLabel):
        self.notes.append(text)

    def on_complete_verified(self, sessionId, acceptance, qaMerge):
        expected = {key: self.receipt[key] for key in ("method", "result", "packagePath", "packageSha256", "candidateSha", "confirmedAt")}
        expected["evidenceUri"] = "cuevi:attachment:" + self.receipt["evidenceAttachmentId"]
        if self.stage != "awaiting_merge" or acceptance != expected or (sessionId, self.session["status"]) != (self.session["id"], "active"):
            return 422, "validation_failed", "verified closeout requires the current acceptance, its original evidence and the current session"
        if self.pull_request["state"] != "merged" or self.pull_request["ciStatus"] != "passed" or qaMerge["localQaSha"] != qaMerge["remoteQaSha"]:
            return 422, "validation_failed", "verified closeout requires the merged pull request, passing checks and matching QA revisions"
        if qaMerge["acceptedCandidateSha"] != self.receipt["candidateSha"] or qaMerge["verifiedAt"] < acceptance["confirmedAt"]:
            return 422, "validation_failed", "QA merge verification must follow acceptance"
        self.stage, self.completion, self.session["status"] = "done", qaMerge, "ended"

    def on_archive(self):
        if self.completion is None:
            return 422, "validation_failed", "archiving a work item without a current trusted completion requires an explicit cancel or hide intent"
        self.archived = True


class BoardHandler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def answer(self, status, body):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("content-length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        board, path = self.server, self.path.split("?")[0]
        if path == f"/v1/work-items/{CARD}":
            return self.answer(200, {"workItem": board.card()})
        if path.endswith("/timeline"):
            return self.answer(200, {"items": [], "sessions": [*board.earlier_sessions, board.session]})
        if path.endswith("/attachments"):
            return self.answer(200, {"items": [{"id": key, "displayName": name} for key, (name, _content) in board.attachments.items()]})
        if path == "/v1/sessions/" + board.session["id"]:
            return self.answer(200, {"session": board.session})
        found = board.attachments.get(path.split("/")[3]) if path.endswith("/content") else None
        self.answer(200, found[1]) if found else self.answer(404, {"error": {"code": "not_found", "message": f"not found: {path}"}})

    def do_POST(self):
        action = self.path.rsplit("/", 1)[-1]
        raw = self.rfile.read(int(self.headers["content-length"]))
        status, message, lands = self.server.fail_once.pop(action, (None, None, True))
        answer = self.server.write(action, raw) if lands else None
        self.answer(*((status, {"error": {"code": "injected", "message": message}}) if status else answer))


class CloseoutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.template = Path(temp.name).resolve()
        who = {f"GIT_{role}_{part}": value for role in ("AUTHOR", "COMMITTER") for part, value in (("NAME", "CI"), ("EMAIL", "ci@example.invalid"))}
        environment = patch.dict(os.environ, who)
        environment.start()
        cls.addClassCleanup(environment.stop)
        origin, main, card = (cls.template / name for name in ("origin.git", "main-repository", "harken-" + CARD))
        for folder, options in ((origin, ["--bare"]), (main, [])):
            subprocess.run(["git", "init", "--template=", "-b", "qa/current", *options, str(folder)], check=True, capture_output=True)
        git(main, "remote", "add", "origin", "git@github.com:xindong/harken-search.git")
        (main / ".gitignore").write_text("build/\n", encoding="utf-8")
        cls.base = cls.commit(main, "base.txt", origin, "qa/current")
        git(main, "worktree", "add", "-b", BRANCH, str(card))
        cls.candidate = cls.commit(card, "sample.txt", origin, BRANCH)

    @staticmethod
    def commit(repo, name, origin, branch):
        (repo / name).write_text(name, encoding="utf-8")
        git(repo, "add", "-A")
        git(repo, "commit", "-m", name)
        git(repo, "push", str(origin), "HEAD:refs/heads/" + branch)
        return git(repo, "rev-parse", "HEAD")

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        shutil.copytree(self.template, self.root, dirs_exist_ok=True)
        self.origin, self.main, self.card = (self.root / name for name in ("origin.git", "main-repository", "harken-" + CARD))
        git(self.main, "worktree", "repair", str(self.card))
        ssh = patch.dict(os.environ, {"GIT_SSH_COMMAND": FAKE_SSH.format(origin=self.origin.as_posix()), "GIT_SSH_VARIANT": "simple"})
        ssh.start()
        self.addCleanup(ssh.stop)

        self.github = GitHub(self.origin, self.base, self.candidate)
        gh = patch.object(closeout.gate, "run_gh", self.github)
        gh.start()
        self.addCleanup(gh.stop)
        self.board = Board(self.candidate, self.card)
        threading.Thread(target=self.board.serve_forever, args=(0.01,), daemon=True).start()
        self.addCleanup(self.board.server_close)
        self.addCleanup(self.board.shutdown)
        self.retests = self.root / "retests.txt"

    def run_closeout(self, *extra, session="session-owner", retest=True, code=0):
        arguments = [CARD, "--service", f"http://127.0.0.1:{self.board.server_port}", "--main-repository", str(self.main)]
        arguments += ["--session", session] if session else []
        command = f"{PYTHON} -c \"open(r'{self.retests}', 'a').write('x'); print('retest ran'); raise SystemExit({code})\""
        arguments += ["--retest", command] if retest else []
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            status = closeout.main([*arguments, *extra])
        return status, output.getvalue()

    @staticmethod
    def during(owner, name, change):
        original = getattr(owner, name)

        def wrapped(*args, **kwargs):
            change()
            return original(*args, **kwargs)
        return patch.object(owner, name, wrapped)

    def left_alone(self):
        """What --check promises not to change: the card, the pull request, branches, working files and the closeout record."""
        record = self.main / ".git" / "card-closeout"
        files = {path: path.read_bytes() for folder in (self.main, self.card, record) for path in folder.rglob("*")
                 if path.is_file() and (folder == record or ".git" not in path.relative_to(folder).parts)}
        branches = [git(repo, "for-each-ref", "refs/heads") for repo in (self.main, self.origin)]
        board = [self.board.card(), self.board.session, self.board.writes, self.board.notes, list(self.board.attachments)]
        return files, branches, git(self.main, "worktree", "list"), json.dumps([board, self.github.state, self.github.actions])

    def assert_only_checked(self, expected, status=0):
        before = self.left_alone()
        result = self.run_closeout("--check")
        self.assertEqual(result[0], status, result[1])
        self.assertIn(expected, result[1])
        self.assertEqual(self.left_alone(), before)

    def assert_stopped(self, result, *reasons, status=2):
        self.assertEqual(result[0], status, result[1])
        for reason in reasons:
            self.assertIn(reason, result[1])
        self.assertFalse(self.board.archived)

    def assert_ready_to_merge(self, result):
        self.assertEqual(result[0], 0, result[1])
        self.assertIn("合入 PR #7", result[1])
        self.assertNotIn("merge", self.github.actions)

    def assert_finished(self, result):
        self.assertEqual(result[0], 0, result[1])
        self.assertEqual((self.board.stage, self.board.archived), ("done", True), result[1])
        self.assertFalse(self.card.exists())
        for repo in (self.main, self.origin):
            self.assertEqual(git(repo, "for-each-ref", "refs/heads/" + BRANCH), "")
        self.assertNotIn(BRANCH, git(self.main, "worktree", "list"))
        self.assertEqual(self.github.actions.count("merge"), 1)
        for action in ("complete-verified", "archive"):
            self.assertEqual(self.board.writes.count(action), 1)

    def test_one_command_finishes_an_accepted_card(self):
        (self.card / "build").mkdir()
        (self.card / "build" / "app.exe").write_bytes(b"built")
        (self.main / "base.txt").write_text("another card's stash", encoding="utf-8")
        git(self.main, "stash", "push")
        (self.main / "base.txt").write_text("someone else's edit", encoding="utf-8")
        self.board.moves_on = True
        result = self.run_closeout("--retest", "git rev-parse HEAD")
        self.assert_finished(result)
        times = re.search(r"开始 .*结束 .*共 .*", result[1]).group()
        self.assertEqual((self.root / (self.card.name + "-ignored-backup") / "build" / "app.exe").read_bytes(), b"built")
        merged = self.github.merge_commit
        self.assertEqual(self.board.completion["localQaSha"], merged)
        self.assertEqual(git(self.main, "rev-parse", "refs/heads/qa/current"), merged)
        self.assertEqual((self.main / "base.txt").read_text(encoding="utf-8"), "someone else's edit")
        self.assertEqual(len(git(self.main, "stash", "list").splitlines()), 1)
        proof = self.board.attachments[self.board.completion["verificationUri"].rsplit(":", 1)[-1]][1].decode("utf-8")
        self.assertIn("retest ran", proof)
        self.assertIn("$ git rev-parse HEAD\n" + merged, proof)
        self.assertEqual(json.loads(proof.rstrip().rsplit("\n", 1)[-1])["qaSha"], merged)
        self.assertEqual(self.board.notes, [])
        writes = list(self.board.writes)
        again = self.run_closeout()
        self.assert_finished(again)
        self.assertIn(times, again[1])
        self.assertEqual(self.board.writes, writes)

    def test_mac_layout_retests_in_the_main_repository_around_the_nested_card_directory(self):
        self.card = self.main / ("harken-mac-" + CARD)
        git(self.main, "worktree", "move", str(self.root / ("harken-" + CARD)), str(self.card))
        self.board.session["workspacePath"] = str(self.card)
        self.board.worked_in(self.main)
        self.board.worked_in(None)
        self.board.worked_in("/Users/someone/qa/accept-r1", branch=None)
        self.assert_finished(self.run_closeout("--retest-dir", str(self.main)))
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.github.merge_commit)

    def test_every_interruption_after_the_merge_resumes_at_the_missing_step(self):
        self.github.offline_after = "merge"
        self.assert_stopped(self.run_closeout(), "没查成", status=1)
        self.assert_stopped(self.run_closeout(retest=False), "缺合并后复测")
        self.assert_stopped(self.run_closeout(code=3), "退出码 3", "retest ran")
        self.assertIn("退出码 3", self.board.notes[-1])
        self.assert_stopped(self.run_closeout("--retest", f"{PYTHON} -c \"open('notes.txt', 'w').write('work')\""), "notes.txt")
        self.assertEqual((self.card / "notes.txt").read_text(encoding="utf-8"), "work")
        self.assertTrue(git(self.origin, "for-each-ref", "refs/heads/" + BRANCH))
        git(self.main, "worktree", "remove", "--force", str(self.card))
        self.card.mkdir()  # Git gave up halfway: a program had this file open
        (self.card / "in-use.txt").write_text("left behind", encoding="utf-8")
        self.assert_stopped(self.run_closeout(), "in-use.txt")
        (self.card / "in-use.txt").unlink()  # an open terminal still keeps the emptied directory alive
        self.board.session["status"] = "stale"  # nobody sent a heartbeat while this waited
        self.board.fail_once["complete-verified"] = (500, "database is locked", False)
        self.assert_stopped(self.run_closeout(), "HTTP 500", "database is locked", status=1)
        self.assertIn("HTTP 500", self.board.notes[-1])
        self.board.fail_once["complete-verified"] = (502, "bad gateway", True)
        self.assert_stopped(self.run_closeout(), "HTTP 502", status=1)
        self.board.fail_once["archive"] = (502, "bad gateway", True)
        self.assertEqual(self.run_closeout()[0], 1)
        self.assert_finished(self.run_closeout())
        self.assertEqual(self.retests.read_text(encoding="utf-8"), "xx")

    def test_directory_owned_by_another_tool_stops_before_done_and_the_registered_session_resumes(self):
        git(self.main, "switch", "-c", "someone-elses-work")
        managed = self.root / "sincere-lamarr"
        git(self.main, "worktree", "move", str(self.card), str(managed))
        self.board.session.update(status="ended", workspacePath=str(managed))
        self.assert_stopped(self.run_closeout(session=None), str(managed), "回收")
        self.assertTrue((managed / "sample.txt").exists())
        self.assertEqual(self.board.stage, "awaiting_merge")
        git(self.main, "worktree", "remove", str(managed))
        self.assert_finished(self.run_closeout(session=None))
        self.assertEqual(git(self.main, "rev-parse", "refs/heads/qa/current"), self.github.merge_commit)
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_main_repository_that_cannot_follow_stops_before_the_retest(self):
        blocker = self.main / "sample.txt"
        blocker.write_text("someone else's file", encoding="utf-8")
        self.assert_stopped(self.run_closeout(), "主仓", "sample.txt")
        self.assertEqual(blocker.read_text(encoding="utf-8"), "someone else's file")
        blocker.unlink()
        git(self.main, "merge", "--ff-only", "refs/remotes/origin/qa/current")
        git(self.main, "commit", "--allow-empty", "-m", "not pushed")
        self.assert_stopped(self.run_closeout(), "主仓", git(self.main, "rev-parse", "HEAD"))
        self.assertFalse(self.retests.exists())
        git(self.main, "reset", "--hard", "HEAD~1")
        self.assert_finished(self.run_closeout())

    def test_directory_never_seen_on_this_machine_is_not_assumed_clean(self):
        for path in (str(self.root / self.card.name.replace("harken-", "elsewhere-")), "/Users/someone/harken-mac-" + CARD, "q:\\tmp\\harken-" + CARD):
            with self.subTest(path=path):
                self.board.earlier_sessions.clear()
                self.board.worked_in(path)
                self.assert_stopped(self.run_closeout("--check"), path)
                self.assert_stopped(self.run_closeout(), path)
                self.assertIn(path, self.board.notes[-1])
                self.assertEqual(self.github.actions, [])
        result = self.run_closeout("--cleaned-elsewhere", "在那台机器上看过，目录已删")
        self.assert_finished(result)
        self.assertIn("在那台机器上看过，目录已删", self.board.attachments["attachment-1"][1].decode("utf-8"))

    def test_every_directory_of_the_card_on_this_machine_is_removed(self):
        drive, unplugged = self.root / "another-drive", self.root / "unplugged"
        clone = drive / self.card.name
        git(self.root, "clone", "--quiet", "-b", BRANCH, str(self.origin), str(clone))
        git(clone, "remote", "set-url", "origin", git(self.main, "remote", "get-url", "origin"))
        self.board.worked_in(clone)
        self.assert_stopped(self.run_closeout(code=3), "退出码 3")
        drive.rename(unplugged)
        self.assert_stopped(self.run_closeout(), "看不到", str(clone))
        unplugged.rename(drive)
        self.board.fail_once["complete-verified"] = (500, "database is locked", False)
        self.assert_stopped(self.run_closeout(), "HTTP 500", status=1)
        self.assertFalse(clone.exists())
        self.assert_finished(self.run_closeout())

    def test_directory_now_on_another_branch_is_left_alone(self):
        product = self.card / "build" / "app.bin"
        product.parent.mkdir()
        product.write_text("in use", encoding="utf-8")

        def taken_over():
            git(self.card, "switch", "-c", "someone-elses-task")

        taken_over()
        for mode in (["--check"], []):
            self.assert_stopped(self.run_closeout(*mode), "换了分支", str(self.card))
        self.assertEqual(self.github.actions, [])
        git(self.card, "switch", BRANCH)
        git(self.card, "branch", "-D", "someone-elses-task")
        with self.during(closeout.Closeout, "run_command", taken_over):
            self.assert_stopped(self.run_closeout(), "换了分支", str(self.card))
        self.assertTrue(product.exists())
        self.assertEqual(self.run_closeout("--cleaned-elsewhere", "目录已经给别的任务用了")[0], 0)
        self.assertTrue(self.board.archived)
        self.assertTrue(product.exists())
        self.assertFalse(git(self.origin, "for-each-ref", "refs/heads/" + BRANCH))

    def test_commits_that_were_never_merged_stop_before_anything_is_moved(self):
        product = self.card / "build" / "app.bin"
        product.parent.mkdir()
        product.write_text("in use", encoding="utf-8")
        git(self.card, "commit", "--allow-empty", "-m", "follow-up work")
        self.assert_stopped(self.run_closeout("--retest-dir", str(self.main)), "没合入", "follow-up work", str(self.card))
        self.assertTrue(product.exists())

    def test_worktree_deleted_by_hand_needs_another_checkout_for_the_retest(self):
        shutil.rmtree(self.card)
        self.assert_stopped(self.run_closeout(), "缺复测目录")
        self.assert_finished(self.run_closeout("--retest-dir", str(self.main)))

    def test_retest_directory_with_other_commits_is_refused(self):
        other = self.root / "other-checkout"
        git(self.main, "worktree", "add", "-b", "someone-elses-work", str(other))
        git(other, "commit", "--allow-empty", "-m", "not merged")
        self.assert_stopped(self.run_closeout("--retest-dir", str(other)), "之外的提交", str(other))
        self.assertFalse(self.retests.exists())

    def test_unsaved_work_in_any_directory_of_the_card_stops_before_the_merge(self):
        leftover = self.root / "another-drive" / self.card.name
        leftover.mkdir(parents=True)
        self.board.worked_in(leftover)
        for folder in (self.card, leftover):
            (folder / "notes.txt").write_text("work", encoding="utf-8")
            for mode in (["--check"], []):
                self.assert_stopped(self.run_closeout(*mode), str(folder), "notes.txt")
            self.assertEqual((folder / "notes.txt").read_text(encoding="utf-8"), "work")
            (folder / "notes.txt").unlink()
        (self.card / "base.txt").write_text("work", encoding="utf-8")
        git(self.card, "stash", "push")
        self.assert_stopped(self.run_closeout(), "stash", BRANCH)
        self.assertEqual(self.github.actions, [])

    def test_check_mode_changes_nothing_whichever_step_comes_next(self):
        def power_cut():
            raise OSError("power cut")

        self.assert_only_checked("从这里开始：合入 PR #7")
        self.github.offline_after = "merge"
        self.run_closeout()
        self.assert_only_checked("从这里开始：把 PR 已合入写回卡片")
        self.board.pull_request = {**self.board.pull_request, "state": "merged"}  # the board noticed by itself; this machine never timed that step
        self.assert_only_checked("复测合入后的 qa/current")
        with self.during(closeout.Closeout, "clean", power_cut):
            self.run_closeout()
        self.assert_only_checked("从这里开始：移除卡目录")
        self.board.fail_once["complete-verified"] = (500, "database is locked", False)
        self.run_closeout()
        self.assert_only_checked("从这里开始：结卡")
        self.board.fail_once["complete-verified"] = (502, "bad gateway", True)
        self.run_closeout()
        self.assert_only_checked("从这里开始：归档")
        self.board.fail_once["archive"] = (502, "bad gateway", True)
        self.run_closeout()
        self.assert_only_checked("已完成并归档")

    def test_card_archived_earlier_is_read_back_without_making_up_an_end_time(self):
        self.board.fail_once["archive"] = (502, "bad gateway", True)
        self.assertEqual(self.run_closeout()[0], 1)
        record = self.main / ".git" / "card-closeout" / CARD / "state.json"
        unfinished = json.loads(record.read_text(encoding="utf-8"))
        closed_elsewhere = {"startedAt": unfinished["startedAt"]}
        for state in (unfinished, closed_elsewhere):
            record.write_text(json.dumps(state), encoding="utf-8")
            for mode in (["--check"], []):
                with self.subTest(state=list(state), mode=mode):
                    before = self.left_alone()
                    status, output = self.run_closeout(*mode)
                    self.assertEqual(status, 0, output)
                    self.assertRegex(output, f"开始 {state['startedAt']}.*{ARCHIVED_AT}")
                    self.assertNotRegex(output, "开始 .*共 ")
                    self.assertEqual(self.left_alone(), before)

    def test_missing_acceptance_items_stop_before_the_merge(self):
        for change, reason in (
            ({"receipt": None}, "缺正式验收回执"),
            ({"acceptance_state": "invalidated"}, "invalidated"),
            ({"pull_request": None}, "没有登记 PR"),
        ):
            with self.subTest(reason=reason), patch.multiple(self.board, **change):
                self.assert_only_checked(reason, status=2)
                self.assert_stopped(self.run_closeout(), reason)
                self.assertIn(reason, self.board.notes[-1])
        self.board.attachments.clear()
        self.assert_stopped(self.run_closeout(), "HTTP 404", "attachment-report", status=1)
        self.assertIn("HTTP 404", self.board.notes[-1])
        self.assertEqual(self.github.actions, [])

    def test_acceptance_withdrawn_midway_stops_before_the_next_change(self):
        def withdraw():
            self.board.acceptance_state = "invalidated"

        with self.during(closeout.gate, "judge", withdraw):
            self.assert_stopped(self.run_closeout(), "invalidated")
        self.assertEqual(self.github.actions, [])
        self.board.acceptance_state = "current"
        with self.during(closeout.Closeout, "run_command", withdraw):
            self.assert_stopped(self.run_closeout(), "invalidated")
        self.assertTrue((self.card / "sample.txt").exists())
        self.assertTrue(git(self.origin, "for-each-ref", "refs/heads/" + BRANCH))
        self.assertNotIn("complete-verified", self.board.writes)

    def test_card_taken_by_someone_else_midway_is_not_written_to(self):
        def taken():
            self.board.session = {**self.board.session, "id": "session-other"}

        for owner, step in ((closeout.gate, "judge"), (closeout.Closeout, "run_command")):
            with self.subTest(step=step), self.during(owner, step, taken):
                self.assert_stopped(self.run_closeout(), "session-owner", status=1)
                self.assertEqual(self.board.notes, [])
                self.assertTrue(self.card.exists())
            self.board.session["id"] = "session-owner"

    def test_card_held_by_another_session_is_left_alone_even_when_that_session_expired(self):
        for status in ("active", "stale"):
            with self.subTest(status=status):
                self.board.session["status"] = status
                self.assert_stopped(self.run_closeout(session=None), "占用", "session-owner", status)
                self.assertEqual((self.board.writes, self.github.actions), ([], []))

    def test_service_out_of_reach_is_never_a_pass(self):
        with patch.object(self.board, "server_port", 0):
            self.assert_stopped(self.run_closeout(), "没连上", status=1)
        self.assertEqual(self.github.actions, [])

    def test_merge_waits_for_builds_without_noise_on_the_card(self):
        self.github.builds = RUNNING
        self.assert_stopped(self.run_closeout(), "还在跑")
        self.assertEqual((self.github.actions, self.board.writes), ([], []))

    def test_gate_problems_stop_the_merge_and_are_written_to_the_card_once(self):
        self.github.threads = [False]
        for _attempt in range(2):
            self.assert_stopped(self.run_closeout(), "审查意见没解决")
        self.assertEqual((self.github.actions, self.board.writes), ([], ["context-notes"]))
        self.assertIn("审查意见没解决", self.board.notes[0])

    def test_checks_on_an_old_base_are_rerun_once_even_when_reopening_was_interrupted(self):
        self.github.merge_into_base("another card", self.github.base())
        self.assert_only_checked("从这里开始：检查跑在旧基线上，关闭再打开 PR #7")
        self.github.offline_after = "close"
        self.assert_stopped(self.run_closeout(), "没查成", status=1)
        self.assertEqual(self.github.state, "CLOSED")
        self.assert_only_checked("从这里开始：重新打开 PR #7")
        for _attempt in range(2):
            self.assert_stopped(self.run_closeout(), "还没开始")
        self.assertEqual(self.github.actions, ["close", "reopen"])
        self.github.run_ids = [21, 22, 23]
        self.assert_stopped(self.run_closeout(), "仍不在最新基线上")
        self.github.tested_base = self.github.base()
        self.assert_ready_to_merge(self.run_closeout("--check"))

    def test_bug_card_needs_a_changed_test_or_manual_step_before_the_merge(self):
        self.board.category = "bug"
        self.assert_stopped(self.run_closeout(), "测试")
        self.assertEqual(self.github.actions, [])
        for proof in ("tests/test_sample.py", "docs/behavior/manual-acceptance-checklist.md"):
            with self.subTest(proof=proof):
                self.github.files = ["src/sample.cpp", proof]
                self.assert_ready_to_merge(self.run_closeout("--check"))

    def test_failure_that_later_passed_must_be_explained_first(self):
        self.github.earlier_failure = True
        self.assert_stopped(self.run_closeout(), "https://example.invalid/flaky")
        self.assertEqual(self.github.actions, [])
        self.assert_ready_to_merge(self.run_closeout("--check", "--flaky-explained", "报告第 3 节"))


if __name__ == "__main__":
    unittest.main()
