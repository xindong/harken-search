"""The PR gate lets a card go to QA early, but never merges on a guess."""
import contextlib
from datetime import datetime, timedelta, timezone
import io
import json
import subprocess
import unittest
from unittest.mock import patch

from tools import pre_qa_gate as gate


HEAD = "a" * 40
BASE = "b" * 40
OLD_BASE = "c" * 40
FAST = "Harken Search / checks"
WINDOWS = "Harken Search / build and test"
MACOS = "Harken Search / macOS build and test"
ALLOW_ESCAPES = "--allow-escape-sequences"
CHECKOUT = "2026-12-28T13:50:20.3812568Z HEAD is now at 73924b2 Merge {head} into {base}\r\n"
COLOURED = CHECKOUT + "2026-12-28T13:50:24.2372001Z \x1b[36;1mpython -m pip install -r requirements-ci.txt\x1b[0m\r\n"  # what job logs look like
COLOURED_CHECKOUT = ("2026-12-28T13:50:20.3812568Z \x1b[1mHEAD is now at \x1b[33m73924b2\x1b[m Merge "
                     "\x1b]8;;https://example.invalid\x1b\\{head}\x1b]8;;\x07 into \x1b[32m{base}\x1b[0m\r\n")


def ago(minutes):
    return (datetime.now(timezone.utc) - timedelta(minutes=minutes)).strftime("%Y-%m-%dT%H:%M:%SZ")


class FakeGitHub:
    """Answers the exact gh calls the gate makes, from one editable pull request."""

    def __init__(self):
        self.state = "OPEN"
        self.draft = False
        self.head = HEAD
        self.base = "qa/current"
        self.mergeable = "MERGEABLE"
        self.created = ago(60)
        self.title = "REQ-1：收尾提速"
        self.body = "改了什么、怎么验的。"
        self.threads = [True]
        self.thread_total = None
        self.reviews = [("greptile-apps", "COMPLETED", "SUCCESS")]
        self.runs = [(11, FAST, "COMPLETED", "SUCCESS"), (12, WINDOWS, "COMPLETED", "SUCCESS"), (13, MACOS, "COMPLETED", "SUCCESS")]
        self.earlier = []
        self.latest_base = BASE
        self.tested_base = BASE
        self.events = {}  # check id -> what started it, when not the pull request
        self.checked_head = self.logged_head = None  # when GitHub answers about another commit
        self.check_total = self.record_total = None  # when there is more than one page
        self.log = CHECKOUT
        self.calls = []

    def __call__(self, *args):
        self.calls.append(args)
        if args[:2] == ("api", "graphql"):
            return json.dumps({"data": {"repository": {"pullRequest": self.pull_request()}}})
        path = args[1]
        if path.endswith("/git/ref/heads/qa/current"):
            return json.dumps({"object": {"sha": self.latest_base}})
        if path.endswith("/logs"):
            return self.log.format(head=self.logged_head or self.head, base=self.tested_base)
        if "/check-runs?" in path:
            runs = self.earlier + self.runs
            return json.dumps({"total_count": self.record_total or len(runs), "check_runs": [
                {"id": number, "name": name, "conclusion": conclusion and conclusion.lower(), "html_url": f"https://example.invalid/{number}"}
                for number, name, _status, conclusion in runs]})
        raise AssertionError("unexpected gh call: " + repr(args))

    def pull_request(self):
        return {
            "number": 7, "url": "https://example.invalid/pull/7", "title": self.title, "body": self.body,
            "state": self.state, "isDraft": self.draft, "createdAt": self.created, "headRefOid": self.head,
            "headRefName": "feature/REQ-1", "baseRefName": self.base, "mergeable": self.mergeable,
            "mergeCommit": None,
            "reviewThreads": {
                "totalCount": len(self.threads) if self.thread_total is None else self.thread_total,
                "nodes": [{"isResolved": resolved} for resolved in self.threads],
            },
            "reviews": {"nodes": [{"commit": {"checkSuites": {"nodes": [
                {"status": status, "conclusion": conclusion, "app": {"slug": slug}} for slug, status, conclusion in self.reviews]}}}]},
            "head": {"nodes": [{"commit": {"oid": self.checked_head or self.head, "statusCheckRollup": {"contexts": {
                "totalCount": self.check_total or len(self.runs),
                "nodes": [{"__typename": "CheckRun", "databaseId": number, "name": name, "status": status, "conclusion": conclusion,
                           "checkSuite": {"workflowRun": {"event": self.events.get(number, "pull_request")}}} for number, name, status, conclusion in self.runs],
            }}}}]},
        }


class InstalledGh:
    """The gh program itself: since 2.97 it prints escape sequences only when told to, before that it does not know the flag."""

    def __init__(self, github, knows_flag):
        self.github, self.knows_flag = github, knows_flag

    def __call__(self, command, **_options):
        allowed = ALLOW_ESCAPES in command
        if allowed and not self.knows_flag:
            return subprocess.CompletedProcess(command, 1, "", f"unknown flag: {ALLOW_ESCAPES}\n\nUsage:  gh api <endpoint> [flags]\n")
        answer = self.github(*(part for part in command[1:] if part != ALLOW_ESCAPES))
        if "\x1b" in answer and self.knows_flag and not allowed:
            return subprocess.CompletedProcess(
                command, 1, "", f"the response contains terminal escape sequences; pass {ALLOW_ESCAPES} to output it anyway\n")
        return subprocess.CompletedProcess(command, 0, answer, "")


class GateTests(unittest.TestCase):
    def setUp(self):
        self.github = FakeGitHub()
        for target, replacement in (("run_gh", self.github), ("pause", lambda seconds: None)):
            patcher = patch.object(gate, target, replacement)
            patcher.start()
            self.addCleanup(patcher.stop)

    def run_gate(self, *extra, candidate=HEAD):
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            code = gate.main(["7", candidate, *extra])
        return code, output.getvalue()

    def assert_blocked(self, reason, *extra, **options):
        code, output = self.run_gate(*extra, **options)
        self.assertEqual(code, 2, output)
        self.assertIn(reason, output)

    def set_run(self, name, status, conclusion):
        self.github.runs = [(number, run, *((status, conclusion) if run == name else (old_status, old_conclusion)))
                            for number, run, old_status, old_conclusion in self.github.runs]

    def test_clean_pull_request_may_go_to_qa_and_may_merge(self):
        code, output = self.run_gate()
        self.assertEqual(code, 0, output)
        self.assertIn("可以送验", output)
        code, output = self.run_gate("--for-merge")
        self.assertEqual(code, 0, output)
        self.assertIn("可以合入", output)

    def test_running_builds_allow_qa_but_never_a_merge(self):
        for name in (WINDOWS, MACOS):
            with self.subTest(name=name):
                self.github.runs = FakeGitHub().runs
                self.set_run(name, "IN_PROGRESS", None)
                code, output = self.run_gate()
                self.assertEqual(code, 0, output)
                self.assertIn("还在跑", output)
                self.assert_blocked("还在跑", "--for-merge")

    def test_unresolved_review_blocks(self):
        self.github.threads = [True, False]
        self.assert_blocked("1 条审查意见没解决")

    def test_review_threads_beyond_one_page_are_not_assumed_resolved(self):
        self.github.thread_total = 101
        self.assert_blocked("没查全")

    def test_conflict_blocks(self):
        self.github.mergeable = "CONFLICTING"
        self.assert_blocked("和最新 qa/current 有冲突")

    def test_unknown_mergeability_is_not_a_pass(self):
        self.github.mergeable = "UNKNOWN"
        self.assert_blocked("还没算出")

    def test_wrong_candidate_or_target_blocks(self):
        self.assert_blocked("不是 PR 最新提交", candidate="d" * 40)
        self.github.base = "main"
        self.assert_blocked("目标分支是 main")

    def test_closed_pull_request_blocks(self):
        self.github.state = "CLOSED"
        self.assert_blocked("关闭")

    def test_any_required_check_that_did_not_pass_blocks(self):
        for name in (FAST, WINDOWS, MACOS):
            for conclusion in ("FAILURE", "CANCELLED", "SKIPPED", "TIMED_OUT"):
                with self.subTest(name=name, conclusion=conclusion):
                    self.github.runs = FakeGitHub().runs
                    self.set_run(name, "COMPLETED", conclusion)
                    self.assert_blocked(name)
            with self.subTest(name=name, conclusion="missing"):
                self.github.runs = [run for run in FakeGitHub().runs if run[1] != name]
                self.assert_blocked(name)

    def test_fast_check_still_running_blocks_qa(self):
        self.set_run(FAST, "QUEUED", None)
        self.assert_blocked(FAST)

    def test_newer_queued_run_replaces_an_older_pass(self):
        self.github.runs.append((21, FAST, "QUEUED", None))
        self.assert_blocked(FAST)

    def test_passing_rerun_replaces_an_older_failure(self):
        self.github.runs.insert(0, (1, WINDOWS, "COMPLETED", "FAILURE"))
        code, output = self.run_gate()
        self.assertEqual(code, 0, output)

    def test_only_checks_of_this_pull_request_and_candidate_count(self):
        self.set_run(WINDOWS, "COMPLETED", "FAILURE")
        self.github.runs.append((21, WINDOWS, "COMPLETED", "SUCCESS"))
        self.github.events = {21: "workflow_dispatch"}
        self.assert_blocked(WINDOWS)
        self.github.runs, self.github.checked_head = FakeGitHub().runs, "d" * 40
        self.assert_blocked("没跑")

    def test_missing_automatic_review_waits_fifteen_minutes_then_is_reported(self):
        self.github.reviews = [("greptile-apps", "QUEUED", None)]
        self.github.created = ago(5)
        self.assert_blocked("自动审查还没出结果")
        self.github.created = ago(16)
        code, output = self.run_gate()
        self.assertEqual(code, 0, output)
        self.assertIn("没有自动审查结果", output)

    def test_one_finished_review_is_enough_even_if_a_later_one_stays_queued(self):
        self.github.created = ago(5)
        self.github.reviews = [("greptile-apps", "COMPLETED", "SUCCESS"), ("greptile-apps", "QUEUED", None)]
        code, output = self.run_gate()
        self.assertEqual(code, 0, output)

    def test_checks_that_ran_on_an_old_base_block_only_the_merge(self):
        self.github.tested_base = OLD_BASE
        self.assertEqual(self.run_gate()[0], 0)
        self.assert_blocked("旧基线", "--for-merge")

    def test_merge_needs_a_chinese_title_and_body(self):
        self.github.body = "English only"
        self.assertEqual(self.run_gate()[0], 0)
        self.assert_blocked("中文", "--for-merge")

    def test_draft_cannot_merge(self):
        self.github.draft = True
        self.assert_blocked("草稿", "--for-merge")

    def test_failure_that_later_passed_is_named_before_a_merge(self):
        self.github.earlier = [(2, MACOS, "COMPLETED", "FAILURE")]
        code, output = self.run_gate("--for-merge")
        self.assertEqual(code, 0, output)
        self.assertIn("https://example.invalid/2", output)


class GateQueryFailureTests(unittest.TestCase):
    """A query that did not work must never look like a pass."""

    def run_gate(self, *extra):
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            code = gate.main(["7", HEAD, *extra])
        return code, output.getvalue()

    def assert_failed(self, reason, *extra):
        code, output = self.run_gate(*extra)
        self.assertEqual(code, 1, output)
        self.assertIn("没查成", output)
        self.assertIn(reason, output)
        self.assertNotIn("可以", output)

    def test_gh_errors_timeouts_and_missing_gh_are_failures(self):
        network = subprocess.CompletedProcess([], 1, "", "error connecting to api.github.com")
        for behaviour in ({"return_value": network}, {"side_effect": FileNotFoundError("gh")}, {"side_effect": subprocess.TimeoutExpired("gh", 120)}):
            with self.subTest(behaviour=behaviour), patch.object(gate.subprocess, "run", **behaviour):
                self.assert_failed("gh")

    def test_unreadable_answers_are_failures(self):
        for answer in ("", "<html>", "{}", '{"data": {"repository": {"pullRequest": null}}}'):
            with self.subTest(answer=answer), patch.object(gate, "run_gh", lambda *args, answer=answer: answer):
                self.assert_failed("PR")

    def test_unreadable_check_log_is_a_failure_not_a_fresh_base(self):
        github = FakeGitHub()
        with patch.object(gate, "run_gh", lambda *args: "no checkout line" if args[1].endswith("/logs") else github(*args)):
            self.assert_failed("日志", "--for-merge")

    def test_partial_answers_or_another_candidates_log_are_failures(self):
        for change, reason, mode in (
            ({"check_total": 101}, "没查全", []),
            ({"record_total": 101}, "没查全", ["--for-merge"]),
            ({"logged_head": "d" * 40}, "日志", ["--for-merge"]),
        ):
            github = FakeGitHub()
            vars(github).update(change)
            with self.subTest(change=change), patch.object(gate, "run_gh", github):
                self.assert_failed(reason, *mode)

    def test_job_logs_give_the_same_verdict_with_old_and_new_gh(self):
        for knows_flag in (False, True):
            for log in (CHECKOUT, CHECKOUT.split(" ", 1)[1], COLOURED, COLOURED_CHECKOUT):
                github = FakeGitHub()
                github.log = log
                with self.subTest(knows_flag=knows_flag, log=log), patch.object(gate.subprocess, "run", InstalledGh(github, knows_flag)):
                    code, output = self.run_gate("--for-merge")
                    self.assertEqual(code, 0, output)
                    github.tested_base = OLD_BASE
                    code, output = self.run_gate("--for-merge")
                    self.assertEqual(code, 2, output)
                    self.assertIn("旧基线 " + OLD_BASE[:8], output)
                    github.logged_head = "d" * 40
                    self.assert_failed("日志", "--for-merge")

    def test_only_a_gh_that_does_not_know_the_flag_is_asked_again(self):
        unknown = "unknown flag: " + ALLOW_ESCAPES
        usage = "\n\nUsage:  gh api <endpoint> [flags]\n"
        for failures in (  # (stderr, stdout) of each failed read; the read after them would succeed
            [("error connecting to api.github.com", "")],
            [(f"gh: Upstream error: {unknown} (HTTP 502)", "")],
            [(f"gh: Upstream error:\n{unknown}{usage}(HTTP 502)", "")],
            [(f"{unknown} (HTTP 502)", "")],
            [("", unknown + usage)],
            [(unknown + usage, ""), ("gh: Service Unavailable (HTTP 503)", "")],
        ):
            github, reads = FakeGitHub(), []

            def run(command, github=github, reads=reads, failures=failures, **_options):
                if command[2].endswith("/logs"):
                    reads.append(command)
                    if len(reads) <= len(failures):
                        stderr, stdout = failures[len(reads) - 1]
                        return subprocess.CompletedProcess(command, 1, stdout, stderr)
                return subprocess.CompletedProcess(command, 0, github(*(part for part in command[1:] if part != ALLOW_ESCAPES)), "")

            with self.subTest(failures=failures), patch.object(gate.subprocess, "run", run):
                self.assert_failed("logs 退出码 1", "--for-merge")
                self.assertEqual([ALLOW_ESCAPES in command for command in reads], [True, False][:len(failures)])

    def test_checkout_line_must_match_from_start_to_end(self):
        for change in (
            {"tested_base": BASE + "f"},  # 41 digits that start with the latest base
            {"tested_base": BASE + "F"},
            {"tested_base": BASE + "-dirty"},
            {"tested_base": BASE + " and more"},
            {"tested_base": BASE + "\x1b[0mf"},
            {"tested_base": BASE[:39]},
            {"logged_head": HEAD + "a"},
            {"log": CHECKOUT.replace("HEAD is", "echo HEAD is")},  # quoted by some other output
        ):
            github = FakeGitHub()
            vars(github).update(change)
            with self.subTest(change=change), patch.object(gate, "run_gh", github):
                self.assert_failed("合并基线", "--for-merge")

    def test_arguments_are_checked_before_any_query(self):
        with patch.object(gate, "run_gh", side_effect=AssertionError("no query expected")):
            for argv in (["7", "abc123"], ["x", HEAD]):
                with self.subTest(argv=argv), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as stopped:
                    gate.main(argv)
                self.assertEqual(stopped.exception.code, 1)


if __name__ == "__main__":
    unittest.main()
