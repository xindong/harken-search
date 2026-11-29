import json
import os
from pathlib import Path
import subprocess
import sys

import pytest


SCRIPT = Path(__file__).resolve().parents[1] / "tools" / "check_allowed_paths.py"
POLICY = {"role": "developer", "allowedPaths": ["src/task.py", "src/generated/"]}
DEFAULT_BASE = "refs/remotes/origin/qa/current"
CARD_BRANCH = "cuevi/TASK-path-guard"


def git(repo, *args):
    result = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    return result.stdout.strip()


def write(repo, name, text):
    path = repo / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


@pytest.fixture
def fixture(tmp_path):
    repo = tmp_path / "repo"
    repo.mkdir()
    git(repo, "init", "--initial-branch=qa/current")
    git(repo, "config", "user.name", "Path guard fixture")
    git(repo, "config", "user.email", "path-guard@example.invalid")
    git(repo, "config", "core.hooksPath", str(tmp_path / "empty-hooks"))
    git(repo, "config", "core.autocrlf", "false")
    git(repo, "config", "status.renames", "true")
    write(repo, "src/task.py", "seed\n")
    write(repo, "src/other.py", "seed\n")
    git(repo, "add", "--all")
    git(repo, "commit", "-m", "Fixture baseline")
    git(repo, "update-ref", DEFAULT_BASE, "HEAD")
    git(repo, "switch", "-c", CARD_BRANCH)
    policy = tmp_path / "allowed.json"
    policy.write_text(json.dumps(POLICY), encoding="utf-8")
    return repo, policy


def run_guard(repo, *args, env=None):
    return subprocess.run(
        [sys.executable, str(SCRIPT), *args],
        cwd=repo,
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )


def run_local(fixture, *args):
    repo, policy = fixture
    return run_guard(repo, "--declaration", str(policy), *args)


def assert_denied(result, path):
    print(f"guard exit={result.returncode}\n{result.stdout}{result.stderr}", end="")
    assert result.returncode == 1, result.stderr
    assert path in result.stderr
    assert "developer" in result.stderr
    assert "src/task.py" in result.stderr
    assert "src/generated/" in result.stderr


def test_allows_declared_paths(fixture):
    repo, _policy = fixture
    write(repo, "src/task.py", "Allowed, committed\n")
    git(repo, "add", "src/task.py")
    git(repo, "commit", "-m", "Allowed fixture commit")
    write(repo, "src/generated/音效 test.txt", "Allowed, untracked\n")
    result = run_local(fixture)
    print(f"guard exit={result.returncode}\n{result.stdout}{result.stderr}", end="")
    assert result.returncode == 0, result.stderr


def test_blocks_committed_path_without_counting_qa_only_changes(fixture):
    repo, _policy = fixture
    git(repo, "switch", "qa/current")
    write(repo, "src/qa-only.txt", "Other task\n")
    git(repo, "add", "--all")
    git(repo, "commit", "-m", "QA advanced independently")
    git(repo, "update-ref", DEFAULT_BASE, "HEAD")
    git(repo, "switch", CARD_BRANCH)
    write(repo, "src/other.py", "Forbidden, committed\n")
    git(repo, "add", "src/other.py")
    git(repo, "commit", "-m", "Outside fixture scope")
    result = run_local(fixture)
    assert_denied(result, "src/other.py")
    assert "src/qa-only.txt" not in result.stderr


def test_blocks_unstaged_tracked_change(fixture):
    repo, _policy = fixture
    write(repo, "src/other.py", "Forbidden, unstaged\n")
    assert_denied(run_local(fixture), "src/other.py")


def test_blocks_untracked_nested_path_without_reducing_to_parent(fixture):
    repo, _policy = fixture
    write(repo, "src/generated-other/越界 file.txt", "Forbidden, untracked\n")
    assert_denied(run_local(fixture), "src/generated-other/越界 file.txt")


@pytest.mark.parametrize("committed", [False, True])
def test_blocks_rename_to_undeclared_path(fixture, committed):
    repo, _policy = fixture
    git(repo, "mv", "src/task.py", "src/renamed.py")
    if committed:
        git(repo, "commit", "-m", "Rename outside fixture scope")
    assert_denied(run_local(fixture), "src/renamed.py")


def test_blocks_staged_addition_even_if_missing_from_worktree(fixture):
    repo, _policy = fixture
    write(repo, "src/staged.py", "Forbidden, staged\n")
    git(repo, "add", "src/staged.py")
    (repo / "src/staged.py").unlink()
    assert_denied(run_local(fixture), "src/staged.py")


def test_ci_and_local_use_the_same_base_and_declaration(fixture):
    repo, _policy = fixture
    base = git(repo, "rev-parse", DEFAULT_BASE)
    write(repo, "src/other.py", "Forbidden\n")
    git(repo, "add", "src/other.py")
    git(repo, "commit", "-m", "Forbidden path in PR head")
    local = run_local(fixture, "--base", base)
    git(repo, "switch", "--detach", "HEAD")
    assert git(repo, "status", "--porcelain=v1") == ""
    ci = run_guard(
        repo,
        "--base",
        base,
        "--ci-scope",
        CARD_BRANCH,
        env={**os.environ, "CUEVI_ALLOWED_PATHS": json.dumps({CARD_BRANCH: POLICY})},
    )
    assert_denied(local, "src/other.py")
    assert (ci.returncode, ci.stdout, ci.stderr) == (local.returncode, local.stdout, local.stderr)


def test_ci_fails_when_branch_has_no_trusted_declaration(fixture):
    repo, _policy = fixture
    result = run_guard(
        repo,
        "--ci-scope",
        CARD_BRANCH,
        env={**os.environ, "CUEVI_ALLOWED_PATHS": "{}"},
    )
    assert result.returncode == 2
    assert CARD_BRANCH in result.stderr


def test_ci_checks_the_pr_head_not_the_merge_checkout_or_worktree(fixture):
    repo, _policy = fixture
    write(repo, "src/task.py", "Allowed by card\n")
    git(repo, "add", "src/task.py")
    git(repo, "commit", "-m", "Allowed PR head")
    pr_head = git(repo, "rev-parse", "HEAD")
    write(repo, "src/other.py", "Outside the scope of this PR\n")
    git(repo, "add", "src/other.py")
    git(repo, "commit", "-m", "Unrelated merge checkout change")
    write(repo, "src/local.txt", "An unrelated worktree file\n")
    result = run_guard(
        repo,
        "--head",
        pr_head,
        "--ci-scope",
        CARD_BRANCH,
        env={**os.environ, "CUEVI_ALLOWED_PATHS": json.dumps({CARD_BRANCH: POLICY})},
    )
    assert result.returncode == 0, result.stderr
    assert "1 changed paths" in result.stdout


def test_invalid_base_fails_closed(fixture):
    result = run_local(fixture, "--base=--all")
    assert result.returncode == 2
    assert "base" in result.stderr.lower()


@pytest.mark.parametrize("path", ["/src", "C:/src", "src/../", "src/*", "src\\task.py"])
def test_invalid_policy_path_fails_closed(fixture, path):
    _repo, policy = fixture
    policy.write_text(json.dumps({"role": "developer", "allowedPaths": [path]}), encoding="utf-8")
    result = run_local(fixture)
    assert result.returncode == 2
    assert "allowedPaths" in result.stderr


@pytest.mark.parametrize(
    "path, scoped, expected", [("src/task.py", True, 0), ("src/other.py", True, 1), ("src/other.py", False, 0)]
)
def test_git_pre_commit_hook_propagates_path_guard_result(fixture, tmp_path, path, scoped, expected):
    repo, policy = fixture
    if not scoped:
        git(repo, "switch", "-c", "manual/another-task")
    write(repo, ".git/info/exclude", "/.cuevi/\n/tools/\n")
    write(repo, ".cuevi/allowed-paths.json", policy.read_text(encoding="utf-8"))
    write(repo, "tools/check_allowed_paths.py", SCRIPT.read_text(encoding="utf-8"))
    hook_dir = tmp_path / "hooks"
    hook_dir.mkdir()
    wrapper = hook_dir / "pre-commit"
    wrapper.write_bytes(b"#!/bin/sh\nexec python tools/check_allowed_paths.py --pre-commit\n")
    wrapper.chmod(0o755)
    write(repo, path, "Hook checked this staged file\n")
    git(repo, "add", path)
    previous_commit = git(repo, "rev-parse", "HEAD")
    result = subprocess.run(
        ["git", "-c", f"core.hooksPath={hook_dir}", "commit", "-m", "Fixture commit under guard"],
        cwd=repo,
        env={**os.environ, "PATH": f"{Path(sys.executable).parent}{os.pathsep}{os.environ['PATH']}"},
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    assert result.returncode == expected, result.stderr
    assert (git(repo, "rev-parse", "HEAD") == previous_commit) == bool(expected)
    if expected:
        assert_denied(result, path)
    elif scoped:
        assert "Path guard passed" in result.stdout + result.stderr
    else:
        assert "Path guard" not in result.stdout + result.stderr
