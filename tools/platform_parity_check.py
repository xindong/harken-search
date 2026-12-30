#!/usr/bin/env python3
"""Fail when the Windows build gains something the macOS build does not have.

The product UI (src/main.cpp and the files split out of it, see SHARED_UI) is
shared, but each platform has its own host:
the Windows frame loop and exit sequence live in WinMain (src/WindowsMain.cpp)
and the macOS ones in src/platform/macos_app_host.mm. Compiling both platforms
does not notice a step the Windows host gained and the Mac host never calls.

This check finds Windows/macOS differences and tracked shared blocks and requires every
one of them to be judged in docs/platform/platform-parity-ledger.json:

  frame-loop-call      A call in WinMain's frame loop or exit sequence that no
                       code compiled on macOS calls (a definition alone does
                       not count; see "What counts as a Mac call" below).
  windows-only-block   An `#ifdef _WIN32` / `#ifndef __APPLE__` block under
                       src/ that has no `#else` branch for the other platform.
  shared-block         Former platform gaps marked with // parity: shared on a
                       Windows and Apple guard. Keep their history visible.
  mac-stub             A source file the macOS product build swaps in as an
                       empty implementation (`*Stub.cpp`, `*_unsupported.cpp`).

Each ledger entry says what the user would lose (`feature`) and one status:

  aligned         macOS already does it; `mac` names where. For a frame-loop
                  call `macSymbol` names the macOS call that does the same job,
                  and the check verifies that call is still there.
  mac-not-needed  It is Windows-only by nature; `reason` explains why.
  pending         macOS still lacks it; `card` names the tracking card ID.

There is no "unknown" status. The check fails when a difference is not in the
ledger, when a ledger entry no longer matches anything (delete or update it),
or when an entry is incomplete.

What counts as a Mac call: the name followed by `(` in the macOS host files,
or in SHARED_UI or src/AppFrameLoop.cpp (the frame steps both hosts call)
outside Windows-only code, where the preceding token makes
it a call rather than a declaration or definition. This is a text scan, not a
compiler: it does not prove the Mac caller runs every frame.

Usage:
  python tools/platform_parity_check.py              # check, exit 1 on drift
  python tools/platform_parity_check.py --inventory  # print every finding as JSON
  python tools/platform_parity_check.py --summary    # counts by kind and status
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable


DEFAULT_LEDGER = Path("docs/platform/platform-parity-ledger.json")
WINDOWS_HOST = Path("src/WindowsMain.cpp")
WINDOWS_ENTRY = re.compile(r"\bint\s+(?:WINAPI|APIENTRY)\s+w?WinMain\s*\(")
LOOP_START = re.compile(r"\bwhile\s*\(\s*running\s*\)")
MAC_HOST_FILES = (
    Path("src/platform/macos_app_host.mm"),
    Path("src/platform/windowsmain_macos.mm"),
)
SHARED_UI = (
    Path("src/main.cpp"),
    Path("src/LibraryTaskProgressUi.cpp"),
    Path("src/WaveformRebuildControl.cpp"),
    Path("src/BatchEditPanel.cpp"),
    Path("src/SidebarFilterInputs.cpp"),
    Path("src/AudioTransferExport.cpp"),
    Path("src/AppSettingsStore.cpp"),
    Path("src/MagicEqBar.cpp"),
    Path("src/WorkspaceSplitters.cpp"),
    Path("src/TransportWidgets.cpp"),
    Path("src/MainWaveformView.cpp"),
    Path("src/LoudnessMeter.cpp"),
    Path("src/InfoMetadataEdit.cpp"),
    Path("src/WaveformRegionInteraction.cpp"),
    Path("src/AppThemeApply.cpp"),
    Path("src/SearchResultText.cpp"),
    Path("src/SpectrogramView.cpp"),
    Path("src/ScanCompletionStatus.cpp"),
    Path("src/NamingRules.cpp"),
    Path("src/LeadingSilenceSkip.cpp"),
    Path("src/BrowserFileList.cpp"),
    Path("src/ProductModePresetDial.cpp"),
    Path("src/ResultsTableColumns.cpp"),
    Path("src/MiniWaveTextureCache.cpp"),
    Path("src/CoverMetadataJobs.cpp"),
    Path("src/WaveformRebuildJobs.cpp"),
    Path("src/SelectedRecordActions.cpp"),
    Path("src/BrowserNavigation.cpp"),
    Path("src/FolderTreeRow.cpp"),
    Path("src/BrowserFolderTree.cpp"),
    Path("src/FolderRemoval.cpp"),
    Path("src/PlaylistActions.cpp"),
    Path("src/MissingRecordsCleanup.cpp"),
    Path("src/DatabaseSwitch.cpp"),
    Path("src/AppStateMemoryGc.cpp"),
    Path("src/ThesaurusStore.cpp"),
    Path("src/FilePlayerDatabase.cpp"),
    Path("src/RandomPlayback.cpp"),
    Path("src/UcsCsvImport.cpp"),
    Path("src/FolderRenameExecution.cpp"),
    Path("src/FolderTreeNode.cpp"),
)
# Shared code both hosts call each frame (src/AppFrameLoop.h). A call there
# runs on macOS as well, so it counts as a Mac call like one in main.cpp.
SHARED_FRAME_LOOP = Path("src/AppFrameLoop.cpp")
CMAKE_FILE = Path("CMakeLists.txt")
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp", ".mm", ".inl"}
STUB_FILE = re.compile(r"(?:Stub|_unsupported)\.(?:c|cc|cpp|mm)$")
CARD_ID = re.compile(r"^(?:BUG|REQ|MAC|WIN|TASK)-\d{8}-[A-Z0-9]+(?:-[A-Z0-9]+)*$")
KINDS = ("frame-loop-call", "windows-only-block", "mac-stub", "shared-block")
STATUSES = ("aligned", "mac-not-needed", "pending")

# Same shapes the 2026-12-21 survey counted: member calls on the app state,
# CamelCase free functions of five or more characters, and namespaced calls.
CALL_NAME = re.compile(
    r"\b((?:state|state_|appState)(?:\.[A-Za-z_][A-Za-z0-9_]*)+"
    r"|aura::[A-Za-z_][A-Za-z0-9_:]*"
    r"|HarkenSearch::[A-Za-z_][A-Za-z0-9_:]*"
    r"|[A-Z][A-Za-z0-9]{4,})\s*\("
)
STATE_RECEIVER = re.compile(r"^(?:state|state_|appState)\.")
# A name preceded by one of these is a call even though an identifier comes first.
CALL_KEYWORDS = {
    "return", "else", "do", "case", "throw", "new", "delete", "co_await",
    "co_return", "co_yield", "sizeof", "not", "and", "or",
}


@dataclass(frozen=True)
class Finding:
    kind: str
    key: str
    location: str
    detail: str


# --------------------------------------------------------------------------
# Source text helpers


def strip_comments_and_strings(text: str) -> str:
    """Blank comments and string/char literals, keeping offsets and newlines."""
    out: list[str] = []
    i = 0
    n = len(text)

    def blank(segment: str) -> str:
        return "".join("\n" if ch == "\n" else " " for ch in segment)

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            end = text.find("\n", i)
            end = n if end < 0 else end
            out.append(blank(text[i:end]))
            i = end
        elif ch == "/" and nxt == "*":
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append(blank(text[i:end]))
            i = end
        elif ch == "R" and nxt == '"' and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            open_paren = text.find("(", i + 2)
            if open_paren < 0:
                out.append(ch)
                i += 1
                continue
            delim = text[i + 2:open_paren]
            close = text.find(")" + delim + '"', open_paren)
            end = n if close < 0 else close + len(delim) + 2
            out.append(blank(text[i:end]))
            i = end
        elif ch in "\"'":
            if ch == "'" and i > 0 and text[i - 1].isalnum():
                # C++14 digit separator (1'000) or a suffix; not a char literal.
                out.append(ch)
                i += 1
                continue
            j = i + 1
            while j < n and text[j] != ch and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            end = min(j + 1, n)
            out.append(blank(text[i:end]))
            i = end
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def line_of(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def matching_brace(text: str, open_index: int) -> int:
    depth = 0
    for index in range(open_index, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return index
    raise ValueError("unbalanced braces")


# --------------------------------------------------------------------------
# Preprocessor regions


_IF = re.compile(r"^\s*#\s*(if|ifdef|ifndef)\b(.*)$")
_ELSE = re.compile(r"^\s*#\s*(else|elif|elifdef|elifndef)\b")
_ENDIF = re.compile(r"^\s*#\s*endif\b")


def classify_condition(directive: str, rest: str) -> str:
    """Return 'win' for a Windows-only first branch, 'notwin' for its inverse."""
    cond = rest.strip()
    cond = re.sub(r"//.*$", "", cond)
    cond = re.sub(r"/\*.*?\*/", "", cond).strip()
    if directive == "ifdef":
        return {"_WIN32": "win", "__APPLE__": "notwin"}.get(cond, "other")
    if directive == "ifndef":
        return {"_WIN32": "notwin", "__APPLE__": "win"}.get(cond, "other")
    compact = cond.replace(" ", "").replace("\t", "")
    while compact.startswith("(") and compact.endswith(")") and _balanced(compact[1:-1]):
        compact = compact[1:-1]
    if compact in _WIN_TERMS:
        return "win"
    if compact in ("!defined(_WIN32)", "!defined_WIN32", "defined(__APPLE__)", "defined__APPLE__", "__APPLE__"):
        return "notwin"
    # A conjunction that requires _WIN32 (or excludes __APPLE__) is compiled on
    # Windows at most, so its first branch is Windows-only. A disjunction is not.
    if "||" not in compact and "&&" in compact:
        terms = [t.strip("()") if _balanced(t.strip("()")) else t for t in compact.split("&&")]
        excludes_windows = any(term in _NOT_WIN_TERMS for term in terms)
        if not excludes_windows and any(term in _WIN_TERMS for term in terms):
            return "win"
    return "other"


_WIN_TERMS = frozenset({"defined(_WIN32)", "defined_WIN32", "_WIN32", "!defined(__APPLE__)", "!defined__APPLE__"})
_NOT_WIN_TERMS = frozenset({"!defined(_WIN32)", "!defined_WIN32", "!_WIN32", "defined(__APPLE__)", "defined__APPLE__", "__APPLE__"})


def _balanced(text: str) -> bool:
    depth = 0
    for ch in text:
        depth += ch == "("
        depth -= ch == ")"
        if depth < 0:
            return False
    return depth == 0


@dataclass
class PreprocessorBlock:
    start: int          # 1-based line of the #if
    else_line: int | None
    end: int            # 1-based line of the #endif
    condition: str      # 'win', 'notwin', 'other'
    header_end: int = 0  # last line of the #if directive (continuation lines)

    def windows_only_lines(self) -> tuple[int, int] | None:
        """1-based inclusive body range compiled only on Windows, if any."""
        if self.condition == "win":
            return (max(self.start, self.header_end) + 1, (self.else_line or self.end) - 1)
        if self.condition == "notwin" and self.else_line is not None:
            return (self.else_line + 1, self.end - 1)
        return None


def preprocessor_blocks(lines: list[str]) -> list[PreprocessorBlock]:
    stack: list[PreprocessorBlock] = []
    blocks: list[PreprocessorBlock] = []
    for number, line in enumerate(lines, 1):
        opened = _IF.match(line)
        if opened:
            rest, last = opened.group(2), number
            while rest.rstrip().endswith("\\") and last < len(lines):
                rest = rest.rstrip()[:-1] + " " + lines[last]
                last += 1
            stack.append(PreprocessorBlock(number, None, number,
                                           classify_condition(opened.group(1), rest), last))
            continue
        if _ELSE.match(line) and stack:
            if stack[-1].else_line is None:
                stack[-1].else_line = number
            continue
        if _ENDIF.match(line) and stack:
            block = stack.pop()
            block.end = number
            blocks.append(block)
    return blocks


def windows_only_line_mask(lines: list[str]) -> list[bool]:
    mask = [False] * (len(lines) + 2)
    for block in preprocessor_blocks(lines):
        span = block.windows_only_lines()
        if span:
            for number in range(span[0], span[1] + 1):
                mask[number] = True
    return mask


# --------------------------------------------------------------------------
# Scanner 1: frame-loop and exit calls


def windows_loop_region(root: Path) -> tuple[str, int, int]:
    raw = (root / WINDOWS_HOST).read_text(encoding="utf-8", errors="replace")
    text = strip_comments_and_strings(raw)
    entry = WINDOWS_ENTRY.search(text)
    if not entry:
        raise SystemExit(f"[platform-parity] 找不到 {WINDOWS_HOST} 的 WinMain，检查工具需要更新")
    body_open = text.index("{", entry.end())
    body_close = matching_brace(text, body_open)
    loop = LOOP_START.search(text, body_open, body_close)
    if not loop:
        raise SystemExit(f"[platform-parity] WinMain 里找不到 while (running) 主循环，检查工具需要更新")
    return text, loop.start(), body_close


def windows_loop_calls(root: Path) -> dict[str, int]:
    """Call key -> first line in WinMain's frame loop and exit sequence."""
    text, start, end = windows_loop_region(root)
    calls: dict[str, int] = {}
    for match in CALL_NAME.finditer(text, start, end):
        key = match.group(1)
        calls.setdefault(key, line_of(text, match.start()))
    return calls


def _is_call_site(text: str, name_start: int) -> bool:
    """True when the identifier at name_start is used as a call expression."""
    i = name_start
    # Walk back over a qualifier such as `aura::ui::` or `Class::`.
    while True:
        j = i
        while j > 0 and text[j - 1] in " \t":
            j -= 1
        if j >= 2 and text[j - 2:j] == "::":
            k = j - 2
            while k > 0 and text[k - 1] in " \t":
                k -= 1
            m = k
            while m > 0 and (text[m - 1].isalnum() or text[m - 1] == "_"):
                m -= 1
            if m == k:
                i = j - 2
                break
            i = m
            continue
        break
    j = i
    while j > 0 and text[j - 1] in " \t\r\n":
        j -= 1
    if j == 0:
        return False
    prev = text[j - 1]
    if prev.isalnum() or prev == "_":
        m = j
        while m > 0 and (text[m - 1].isalnum() or text[m - 1] == "_"):
            m -= 1
        return text[m:j] in CALL_KEYWORDS
    if prev == ">":
        return j >= 2 and text[j - 2] == "-"   # obj->Name(
    if prev == "&":
        return j >= 2 and text[j - 2] == "&"   # a && Name(
    if prev == "*":
        return False                           # pointer return type
    if prev == "~":
        return False                           # destructor
    return True


def mac_call_text(root: Path) -> str:
    """Code compiled on macOS where a host-level call would appear."""
    parts: list[str] = []
    for relative in MAC_HOST_FILES:
        path = root / relative
        if path.exists():
            parts.append(strip_comments_and_strings(path.read_text(encoding="utf-8", errors="replace")))
    for relative in (*SHARED_UI, SHARED_FRAME_LOOP):
        shared = root / relative
        if not shared.exists():
            continue
        raw = shared.read_text(encoding="utf-8", errors="replace")
        lines = strip_comments_and_strings(raw).split("\n")
        mask = windows_only_line_mask(raw.split("\n"))
        parts.append("\n".join("" if mask[number] else line
                               for number, line in enumerate(lines, 1)))
    return "\n".join(parts)


def has_mac_call(mac_text: str, key: str) -> bool:
    if STATE_RECEIVER.match(key):
        # Any receiver: the Mac host may name its AppState differently.
        member = re.escape(STATE_RECEIVER.sub("", key, count=1))
        return re.search(r"(?:\.|->)" + member + r"\s*\(", mac_text) is not None
    simple = key.split("::")[-1]
    pattern = re.compile(r"\b" + re.escape(simple) + r"\s*\(")
    for match in pattern.finditer(mac_text):
        if _is_call_site(mac_text, match.start()):
            return True
    return False


def scan_frame_loop(root: Path, mac_text: str) -> list[Finding]:
    findings = []
    for key, line in sorted(windows_loop_calls(root).items()):
        if not has_mac_call(mac_text, key):
            findings.append(Finding("frame-loop-call", key, f"{WINDOWS_HOST.as_posix()}:{line}",
                                    f"Windows 主循环/退出流程调用了 {key}，macOS 代码里没有调用它"))
    return findings


# --------------------------------------------------------------------------
# Scanner 2: Windows-only preprocessor blocks without a macOS branch


def block_anchor(lines: list[str], first: int, last: int) -> str:
    for number in range(first, last + 1):
        stripped = lines[number - 1].strip()
        if stripped and not stripped.startswith(("//", "/*", "*")):
            return re.sub(r"\s+", " ", stripped)[:160]
    return "<empty>"


def scan_windows_only_blocks(root: Path) -> list[Finding]:
    findings = []
    src = root / "src"
    for path in sorted(p for p in src.rglob("*") if p.suffix in SOURCE_SUFFIXES and p.is_file()):
        relative = path.relative_to(root).as_posix()
        if "/graphify-out/" in f"/{relative}":
            continue
        lines = path.read_text(encoding="utf-8", errors="replace").split("\n")
        seen: Counter[str] = Counter()
        # Former gaps kept under a dual-platform guard remain auditable.
        # Count these separately, without removing any Windows-only finding.
        shared: Counter[str] = Counter()
        mask = windows_only_line_mask(lines) if any("// parity: shared" in line for line in lines) else None
        for block in sorted(preprocessor_blocks(lines), key=lambda b: b.start):
            if (mask is not None and not mask[block.start] and block.else_line is None
                    and lines[block.start - 1].strip() == "#if defined(_WIN32) || defined(__APPLE__) // parity: shared"):
                anchor = block_anchor(lines, block.start + 1, block.end - 1)
                shared[anchor] += 1
                findings.append(Finding("shared-block", f"{relative}|{anchor}|{shared[anchor]}",
                                        f"{relative}:{block.start}", "两端共用的原平台差异项"))
            if block.condition != "win" or block.else_line is not None:
                continue
            anchor = block_anchor(lines, max(block.start, block.header_end) + 1, block.end - 1)
            seen[anchor] += 1
            key = f"{relative}|{anchor}|{seen[anchor]}"
            findings.append(Finding("windows-only-block", key, f"{relative}:{block.start}",
                                    f"第 {block.start}-{block.end} 行只在 Windows 编译，没有 macOS 分支"))
    return findings


# --------------------------------------------------------------------------
# Scanner 3: empty implementations the macOS product build swaps in


def _cmake_branch(condition: str | None, previous: list[str]) -> str:
    """'mac', 'notmac' or 'any' for one if/elseif/else branch.

    condition None means `else()`; previous holds the earlier conditions.
    """
    def kind(cond: str) -> str:
        c = " ".join(cond.split()).upper()
        if "NOT APPLE" in c or c == "WIN32" or c == "MSVC":
            return "notmac"
        if c in ("APPLE", "NOT WIN32") or (c.startswith("APPLE ") and " OR " not in c):
            return "mac"
        return "any"
    if condition is not None:
        return kind(condition)
    earlier = [kind(c) for c in previous]
    if "notmac" in earlier and " ".join(previous[0].split()).upper() in ("WIN32", "MSVC"):
        return "mac"
    if "mac" in earlier:
        return "notmac"
    return "any"


def _stub_compiles_only_off_windows(root: Path, relative: str) -> bool:
    path = root / relative
    if not path.exists():
        return False
    for line in path.read_text(encoding="utf-8", errors="replace").split("\n"):
        opened = _IF.match(line)
        if opened:
            return classify_condition(opened.group(1), opened.group(2)) == "notwin"
    return False


def _cmake_commands(text: str) -> Iterable[tuple[str, str, int]]:
    """Yield (command, argument text, 1-based line) for each CMake command."""
    text = "\n".join(re.sub(r"(?<![\\$])#.*$", "", line) for line in text.split("\n"))
    for match in re.finditer(r"(?m)^[ \t]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(", text):
        depth, index = 0, match.end() - 1
        while index < len(text):
            if text[index] == "(":
                depth += 1
            elif text[index] == ")":
                depth -= 1
                if depth == 0:
                    break
            index += 1
        yield match.group(1).lower(), text[match.end():index], line_of(text, match.start())


def scan_mac_stubs(root: Path) -> list[Finding]:
    """Empty implementations the macOS product build compiles.

    Counted: `*Stub.cpp` / `*_unsupported.cpp` reaching APP_SOURCES on macOS,
    written directly or through a `set(VAR ...)` source variable, when either
    the file or the variable value is chosen in a macOS-only CMake branch, or
    the file is added for every platform but guarded by `#ifndef _WIN32`.
    """
    path = root / CMAKE_FILE
    if not path.exists():
        return []
    stack: list[tuple[str, list[str]]] = []
    variables: dict[str, list[tuple[str, bool]]] = {}
    findings: dict[str, Finding] = {}

    def consider(token: str, mac_only: bool, number: int) -> None:
        if not STUB_FILE.search(token):
            return
        if mac_only or _stub_compiles_only_off_windows(root, token):
            findings.setdefault(token, Finding(
                "mac-stub", token, f"{CMAKE_FILE.as_posix()}:{number}",
                f"macOS 正式版编译的是空实现 {token}"))

    for command, args, number in _cmake_commands(path.read_text(encoding="utf-8", errors="replace")):
        if command == "if":
            stack.append((_cmake_branch(args, []), [args]))
            continue
        if command == "elseif" and stack:
            conditions = stack[-1][1]
            stack[-1] = (_cmake_branch(args, conditions), conditions + [args])
            continue
        if command == "else" and stack:
            stack[-1] = (_cmake_branch(None, stack[-1][1]), stack[-1][1])
            continue
        if command == "endif" and stack:
            stack.pop()
            continue
        branches = [frame[0] for frame in stack]
        if "notmac" in branches:
            continue
        in_mac = "mac" in branches
        words = args.split()
        if command == "set" and words and words[0] != "APP_SOURCES":
            values = [(w, in_mac) for w in words[1:] if not w.isupper()]
            if values:
                variables[words[0]] = values
            continue
        if command == "set" and words:
            sources = words[1:]
        elif command == "list" and len(words) >= 2 and words[0].upper() == "APPEND" and words[1] == "APP_SOURCES":
            sources = words[2:]
        else:
            continue
        for token in sources:
            ref = re.fullmatch(r"\$\{([A-Za-z0-9_]+)\}", token)
            if ref:
                for value, set_on_mac in variables.get(ref.group(1), []):
                    consider(value, in_mac or set_on_mac, number)
            else:
                consider(token, in_mac, number)
    return sorted(findings.values(), key=lambda f: f.key)


# --------------------------------------------------------------------------
# Ledger


def load_ledger(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise SystemExit(f"[platform-parity] 清单不存在：{path}")
    except json.JSONDecodeError as error:
        raise SystemExit(f"[platform-parity] 清单不是合法 JSON：{path}: {error}")


def validate_entry(entry: dict, mac_text: str) -> list[str]:
    problems = []
    kind = entry.get("kind")
    status = entry.get("status")
    if kind not in KINDS:
        problems.append(f"kind 必须是 {' / '.join(KINDS)} 之一")
    if status not in STATUSES:
        problems.append(f"status 必须是 {' / '.join(STATUSES)} 之一（不允许 unknown）")
    if not str(entry.get("feature", "")).strip():
        problems.append("缺 feature（用户看得懂的功能名）")
    if status == "aligned":
        if not str(entry.get("mac", "")).strip():
            problems.append("aligned 要写 mac：macOS 在哪里做了同一件事")
        symbol = str(entry.get("macSymbol", "")).strip()
        if kind == "frame-loop-call":
            if not symbol:
                problems.append("frame-loop-call 的 aligned 要写 macSymbol：macOS 上做同一件事的调用名")
            elif not has_mac_call(mac_text, symbol):
                problems.append(f"macSymbol {symbol} 在 macOS 代码里已经找不到调用")
    elif status == "mac-not-needed":
        if len(str(entry.get("reason", "")).strip()) < 4:
            problems.append("mac-not-needed 要写 reason：为什么 macOS 不需要")
    elif status == "pending":
        if not CARD_ID.match(str(entry.get("card", ""))):
            problems.append("pending 要写 card：补齐它的任务卡号")
    return problems


def check(root: Path, ledger_path: Path) -> tuple[list[str], list[Finding], list[dict]]:
    ledger = load_ledger(ledger_path)
    entries = ledger.get("items", [])
    mac_text = mac_call_text(root)
    findings = scan_frame_loop(root, mac_text) + scan_windows_only_blocks(root) + scan_mac_stubs(root)
    found = {(f.kind, f.key): f for f in findings}

    errors: list[str] = []
    seen: set[tuple[str, str]] = set()
    for index, entry in enumerate(entries):
        ident = (entry.get("kind"), entry.get("key"))
        label = f"清单第 {index + 1} 项 [{ident[0]}] {ident[1]}"
        if ident in seen:
            errors.append(f"{label}：重复登记")
            continue
        seen.add(ident)
        for problem in validate_entry(entry, mac_text):
            errors.append(f"{label}（{entry.get('feature', '')}）：{problem}")
        if ident not in found:
            if entry.get("kind") == "frame-loop-call" and entry.get("status") == "pending":
                hint = "macOS 已经接上或 Windows 已删掉这一步：确认后把这一项删掉"
            else:
                hint = "代码里已经没有这一项：删掉或按新位置更新 key"
            errors.append(f"{label}（{entry.get('feature', '')}）：{hint}")

    for (kind, key), finding in sorted(found.items()):
        if (kind, key) not in seen:
            errors.append(
                f"未登记的平台差异 [{kind}] {key}\n"
                f"    位置：{finding.location}\n"
                f"    说明：{finding.detail}\n"
                f"    处理：在 macOS 接上同一步；或在 {DEFAULT_LEDGER.as_posix()} 登记 "
                f"aligned / mac-not-needed（写原因）/ pending（写卡号）"
            )
    return errors, findings, entries


def summary(entries: Iterable[dict]) -> str:
    counts = Counter((e.get("kind"), e.get("status")) for e in entries)
    rows = ["kind | aligned | mac-not-needed | pending", "--- | --- | --- | ---"]
    for kind in KINDS:
        rows.append(f"{kind} | " + " | ".join(str(counts[(kind, s)]) for s in STATUSES))
    cards = sorted({e.get("card") for e in entries if e.get("status") == "pending"})
    rows.append("")
    rows.append("pending cards: " + (", ".join(cards) if cards else "none"))
    return "\n".join(rows)


def _utf8_console() -> None:
    """Report in UTF-8 whatever the console code page (Windows runners use cp1252)."""
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")


def main(argv: list[str] | None = None) -> int:
    _utf8_console()
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--ledger", type=Path, default=None)
    parser.add_argument("--inventory", action="store_true", help="print every finding as JSON and exit")
    parser.add_argument("--summary", action="store_true", help="print ledger counts after checking")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    ledger_path = args.ledger or (root / DEFAULT_LEDGER)

    if args.inventory:
        mac_text = mac_call_text(root)
        findings = scan_frame_loop(root, mac_text) + scan_windows_only_blocks(root) + scan_mac_stubs(root)
        json.dump([f.__dict__ for f in findings], sys.stdout, ensure_ascii=False, indent=1)
        print()
        return 0

    errors, findings, entries = check(root, ledger_path)
    by_kind = Counter(f.kind for f in findings)
    print(f"[platform-parity] 发现差异 {len(findings)} 项："
          + "，".join(f"{k} {by_kind[k]}" for k in KINDS)
          + f"；清单登记 {len(entries)} 项")
    if args.summary:
        print(summary(entries))
    if errors:
        print(f"[platform-parity] 失败：{len(errors)} 处需要处理", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1
    print("[platform-parity] 通过：每一项 Windows/macOS 差异都已登记且判定完整")
    return 0


if __name__ == "__main__":
    sys.exit(main())
