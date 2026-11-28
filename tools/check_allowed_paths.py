"""Reject changes outside a Cuevi card's declared repository paths."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


DEFAULT_BASE = "refs/remotes/origin/qa/current"
LOCAL_DECLARATION = ".cuevi/allowed-paths.json"
CI_DECLARATIONS = "CUEVI_ALLOWED_PATHS"
CARD_BRANCH_PREFIX = "cuevi/"


class GuardError(Exception):
    pass


def run_git(*args, cwd=None):
    result = subprocess.run(["git", *args], cwd=cwd, capture_output=True, check=False)
    if result.returncode:
        detail = result.stderr.decode("utf-8", errors="replace").strip()
        raise GuardError(detail or f"git {args[0]} exited {result.returncode}")
    return result.stdout


def nul_records(output):
    if not output:
        return []
    if not output.endswith(b"\0"):
        raise GuardError("Git returned incomplete path records")
    return output[:-1].split(b"\0")


def resolve_commit(root, ref, role):
    try:
        resolved = run_git("rev-parse", "--verify", "--end-of-options", f"{ref}^{{commit}}", cwd=root)
    except GuardError as error:
        raise GuardError(f"cannot resolve {role} {ref!r}: {error}") from error
    return resolved.decode("ascii").strip()


def changed_paths(root, base_ref, head_ref, include_worktree):
    base_sha = resolve_commit(root, base_ref, "base")
    head_sha = resolve_commit(root, head_ref, "head")
    committed = run_git(
        "diff", "--name-only", "-z", "--no-renames", "--ignore-submodules=none",
        f"{base_sha}...{head_sha}", "--", cwd=root,
    )
    paths = set(nul_records(committed))
    if not include_worktree:
        return base_sha, paths
    status = run_git(
        "status", "--porcelain=v1", "-z", "--untracked-files=all", "--no-renames", "--ignore-submodules=none", cwd=root
    )
    for entry in nul_records(status):
        if len(entry) < 4 or entry[2:3] != b" " or b"R" in entry[:2] or b"C" in entry[:2]:
            raise GuardError("unexpected Git status record")
        paths.add(entry[3:])
    return base_sha, paths


def normalized_path(path):
    if (
        not isinstance(path, str)
        or any(char in path for char in "\\:*?")
        or not path.isprintable()
        or any(part in ("", ".", "..") for part in path.removesuffix("/").split("/"))
    ):
        raise GuardError(f"invalid allowedPaths entry: {path!r}; use a relative Git path")
    return path.encode("utf-8")


def load_declaration(root, declaration, ci_scope):
    if ci_scope is None:
        data = json.loads((root / (declaration or LOCAL_DECLARATION)).read_text(encoding="utf-8-sig"))
    else:
        raw = os.environ.get(CI_DECLARATIONS)
        if not raw:
            raise GuardError(f"{CI_DECLARATIONS} has no declaration for {ci_scope!r}")
        declarations = json.loads(raw)
        if not isinstance(declarations, dict) or ci_scope not in declarations:
            raise GuardError(f"{CI_DECLARATIONS} has no declaration for {ci_scope!r}")
        data = declarations[ci_scope]
    if not isinstance(data, dict):
        raise GuardError("declaration must be an object with role and allowedPaths")
    role = data.get("role")
    paths = data.get("allowedPaths")
    if not isinstance(role, str) or not role.strip() or not role.isprintable():
        raise GuardError("declaration requires a nonempty role")
    if not isinstance(paths, list) or not paths:
        raise GuardError("declaration requires nonempty allowedPaths")
    return role, {normalized_path(path) for path in paths}


def render_path(path):
    return json.dumps(path.decode("utf-8", errors="backslashreplace"), ensure_ascii=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default=DEFAULT_BASE, help=f"Git base commit or ref (default: {DEFAULT_BASE})")
    parser.add_argument("--head", default="HEAD", help="Git PR head commit or ref (CI mode only)")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--declaration", type=Path, help=f"UTF-8 policy file (default: {LOCAL_DECLARATION})")
    source.add_argument("--ci-scope", help=f"branch key in the {CI_DECLARATIONS} environment variable")
    source.add_argument("--pre-commit", action="store_true", help="from a Git hook, check only cuevi/ branches")
    args = parser.parse_args()
    if args.head != "HEAD" and args.ci_scope is None:
        parser.error("--head requires --ci-scope")
    try:
        root = Path(run_git("rev-parse", "--show-toplevel").decode("utf-8").rstrip("\r\n"))
        if args.pre_commit:
            branch = run_git("rev-parse", "--abbrev-ref", "HEAD", cwd=root).decode("utf-8").strip()
            if not branch.startswith(CARD_BRANCH_PREFIX):
                return 0
        role, allowed = load_declaration(root, args.declaration, args.ci_scope)
        base_sha, paths = changed_paths(root, args.base, args.head, args.ci_scope is None)
    except (GuardError, OSError, ValueError) as error:
        print(f"Path guard could not check the card: {error}", file=sys.stderr)
        return 2

    directories = tuple(path for path in allowed if path.endswith(b"/"))
    denied = sorted(path for path in paths if path not in allowed and not path.startswith(directories))
    if denied:
        print(f"Path guard blocked changes outside the declared scope for {role}:", file=sys.stderr)
        for path in denied:
            print(f"  {render_path(path)}", file=sys.stderr)
        print("Allowed paths: " + ", ".join(render_path(path) for path in sorted(allowed)), file=sys.stderr)
        print(f"Base: {base_sha}", file=sys.stderr)
        return 1
    print(f"Path guard passed for {role} ({len(paths)} changed paths, base {base_sha}).")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.exit(main())
