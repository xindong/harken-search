"""Guard: a Windows step the macOS build does not have must not merge unjudged.

tools/platform_parity_check.py finds Windows frame-loop/exit calls the Mac
host never calls, Windows-only `#ifdef` blocks without a macOS branch, and
empty implementations the Mac build compiles. Every finding has to be judged
in docs/platform/platform-parity-ledger.json (REQ-20261221-PLATFORM-GAP-GUARD).
"""

from __future__ import annotations

import json
import re
import shutil
import sys
import textwrap
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import platform_parity_check as parity  # noqa: E402

LEDGER = ROOT / "docs/platform/platform-parity-ledger.json"
CARD = "REQ-20261221-PLATFORM-GAP-GUARD"


# ---------------------------------------------------------------------------
# The real repository


def test_repository_ledger_judges_every_difference():
    errors, findings, entries = parity.check(ROOT, LEDGER)
    assert errors == [], "\n".join(errors)
    assert len(findings) == len(entries)
    assert {f.kind for f in findings} == set(parity.KINDS)


def test_ledger_has_no_unknown_and_every_entry_is_complete():
    entries = json.loads(LEDGER.read_text(encoding="utf-8"))["items"]
    assert entries
    for entry in entries:
        assert entry["status"] in parity.STATUSES, entry
        assert entry["feature"].strip(), entry
        assert "unknown" not in json.dumps(entry, ensure_ascii=False).lower(), entry
        if entry["status"] == "pending":
            assert parity.CARD_ID.match(entry["card"]), entry
        if entry["status"] == "mac-not-needed":
            assert len(entry["reason"]) >= 4, entry


def test_public_checks_run_the_guard_on_both_platforms():
    # Each command is its own single-line step: a multi-line pwsh `run:` only
    # reports the last command's exit code, which hid the checker failing on
    # the Windows runner (independent acceptance of PR #517).
    workflow = (ROOT / ".github/workflows/public-checks.yml").read_text(encoding="utf-8")
    for job in ("windows-build:", "macos-build:"):
        body = workflow.split(job, 1)[1]
        body = re.split(r"\n  [a-z][a-z0-9-]*:\n", body, maxsplit=1)[0]
        assert re.search(r"(?m)^ +run: python tools/platform_parity_check\.py --summary$", body), job
        assert re.search(r"(?m)^ +run: python -m pytest -q tests/test_platform_parity_check\.py$", body), job


def _run_cli(root: Path, encoding: str):
    import os
    import subprocess
    env = {**os.environ, "PYTHONIOENCODING": encoding}
    return subprocess.run([sys.executable, str(ROOT / "tools/platform_parity_check.py"), "--root", str(root), "--summary"],
                          capture_output=True, env=env)


@pytest.mark.parametrize("encoding", ["cp1252", "ascii", "utf-8"])
def test_cli_reports_green_and_red_on_a_non_utf8_console(mini: Path, encoding: str):
    # The Windows runner console is cp1252; the Chinese report must not crash it.
    ledger = mini / "docs/platform/platform-parity-ledger.json"
    red = _run_cli(mini, encoding)
    assert red.returncode == 1, red.stderr.decode("utf-8", "replace")
    assert b"Traceback" not in red.stderr
    assert "未登记的平台差异".encode("utf-8") in red.stderr
    _, findings, _ = parity.check(mini, ledger)
    ledger.write_text(json.dumps({"schema": 1, "items": [
        {"kind": f.kind, "key": f.key, "feature": "测试", "status": "pending", "card": CARD} for f in findings
    ]}, ensure_ascii=False), encoding="utf-8")
    green = _run_cli(mini, encoding)
    assert green.returncode == 0, green.stderr.decode("utf-8", "replace")
    assert b"Traceback" not in green.stderr


# ---------------------------------------------------------------------------
# Acceptance on a copy of the real tree: add a Windows step, Mac not wired


@pytest.fixture()
def repo_copy(tmp_path: Path) -> Path:
    shutil.copytree(ROOT / "src", tmp_path / "src",
                    ignore=shutil.ignore_patterns("graphify-out"))
    shutil.copy2(ROOT / "CMakeLists.txt", tmp_path / "CMakeLists.txt")
    (tmp_path / "docs/platform").mkdir(parents=True)
    shutil.copy2(LEDGER, tmp_path / "docs/platform/platform-parity-ledger.json")
    return tmp_path


def _inject_windows_loop_call(root: Path, call: str) -> None:
    path = root / "src/WindowsMain.cpp"
    text = path.read_text(encoding="utf-8")
    marker = "    while (running) {\n"
    assert marker in text
    path.write_text(text.replace(marker, marker + f"        {call};\n", 1), encoding="utf-8")


def _add_ledger_entry(root: Path, entry: dict) -> Path:
    path = root / "docs/platform/platform-parity-ledger.json"
    ledger = json.loads(path.read_text(encoding="utf-8"))
    ledger["items"].append(entry)
    path.write_text(json.dumps(ledger, ensure_ascii=False), encoding="utf-8")
    return path


def test_new_windows_loop_call_goes_red_then_green_when_registered(repo_copy: Path):
    _inject_windows_loop_call(repo_copy, "PumpParityProbeStep(state)")
    ledger = repo_copy / "docs/platform/platform-parity-ledger.json"
    errors, _, _ = parity.check(repo_copy, ledger)
    assert len(errors) == 1
    assert "[frame-loop-call] PumpParityProbeStep" in errors[0]
    assert "src/WindowsMain.cpp:" in errors[0]
    assert parity.main(["--root", str(repo_copy)]) == 1

    _add_ledger_entry(repo_copy, {"kind": "frame-loop-call", "key": "PumpParityProbeStep",
                                  "feature": "测试用步骤", "status": "pending", "card": CARD})
    errors, _, _ = parity.check(repo_copy, ledger)
    assert errors == []
    assert parity.main(["--root", str(repo_copy)]) == 0


def test_new_windows_loop_call_goes_green_when_mac_calls_it(repo_copy: Path):
    _inject_windows_loop_call(repo_copy, "PumpParityProbeStep(state)")
    host = repo_copy / "src/platform/macos_app_host.mm"
    text = host.read_text(encoding="utf-8")
    marker = "        PumpFinderDropImport(state);\n"
    assert marker in text
    host.write_text(text.replace(marker, marker + "        PumpParityProbeStep(state);\n", 1),
                    encoding="utf-8")
    errors, _, _ = parity.check(repo_copy, repo_copy / "docs/platform/platform-parity-ledger.json")
    assert errors == []


def test_mac_catching_up_flags_the_stale_pending_entry(repo_copy: Path):
    _inject_windows_loop_call(repo_copy, "PumpParityProbeStep(state)")
    ledger = _add_ledger_entry(repo_copy, {"kind": "frame-loop-call", "key": "PumpParityProbeStep",
                                           "feature": "测试用步骤", "status": "pending", "card": CARD})
    assert parity.check(repo_copy, ledger)[0] == []
    host = repo_copy / "src/platform/macos_app_host.mm"
    text = host.read_text(encoding="utf-8")
    marker = "        PumpFinderDropImport(state);\n"
    assert marker in text
    host.write_text(text.replace(marker, marker + "        PumpParityProbeStep(state);\n", 1),
                    encoding="utf-8")
    errors, _, _ = parity.check(repo_copy, repo_copy / "docs/platform/platform-parity-ledger.json")
    assert len(errors) == 1
    assert "PumpParityProbeStep" in errors[0] and "删掉" in errors[0]


def test_new_windows_only_block_goes_red(repo_copy: Path):
    path = repo_copy / "src/FolderAutoplayWait.cpp"
    path.write_text(path.read_text(encoding="utf-8") +
                    "\n#ifdef _WIN32\nstatic int ParityProbeWindowsOnly() { return 1; }\n#endif\n",
                    encoding="utf-8")
    errors, _, _ = parity.check(repo_copy, repo_copy / "docs/platform/platform-parity-ledger.json")
    assert len(errors) == 1
    assert "[windows-only-block] src/FolderAutoplayWait.cpp|static int ParityProbeWindowsOnly()" in errors[0]


# ---------------------------------------------------------------------------
# Scanner rules on a small synthetic tree


def _write(root: Path, relative: str, body: str) -> None:
    path = root / relative
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(textwrap.dedent(body), encoding="utf-8")


@pytest.fixture()
def mini(tmp_path: Path) -> Path:
    _write(tmp_path, "src/WindowsMain.cpp", """
        int WINAPI WinMain(HINSTANCE h, HINSTANCE, LPSTR, int) {
            Setup(state);
            while (running) {
                PumpSharedStep(state);
                PumpDefinedOnlyStep(state);
                state.database.closeLater();
            }
            FinishExit(state);
            return 0;
        }
        """)
    _write(tmp_path, "src/platform/macos_app_host.mm", """
        // PumpCommentOnly(state);
        static const char* kText = "FinishExit(state)";
        - (void)renderFrame {
            PumpSharedStep(state);
            _appState->database.closeLater();
        }
        """)
    _write(tmp_path, "src/platform/windowsmain_macos.mm", "")
    _write(tmp_path, "src/main.cpp", """
        void PumpDefinedOnlyStep(AppState& state) {
        }
        void PumpSharedStep(AppState& state);
        #ifdef _WIN32
        void CallsFinish() { FinishExit(state); }
        #endif
        """)
    _write(tmp_path, "CMakeLists.txt", "")
    _write(tmp_path, "docs/platform/platform-parity-ledger.json", '{"schema":1,"items":[]}')
    return tmp_path


def _keys(findings):
    return sorted((f.kind, f.key) for f in findings)


def test_definitions_comments_strings_and_windows_code_do_not_count_as_mac_calls(mini: Path):
    findings = parity.scan_frame_loop(mini, parity.mac_call_text(mini))
    assert _keys(findings) == [
        ("frame-loop-call", "FinishExit"),
        ("frame-loop-call", "PumpDefinedOnlyStep"),
    ]


def test_windows_only_blocks_without_mac_branch_are_found(mini: Path):
    _write(mini, "src/feature.cpp", """
        #ifdef _WIN32
        int OnlyWindows() { return 1; }
        #endif
        #ifdef _WIN32
        int BothA() { return 1; }
        #else
        int BothA() { return 2; }
        #endif
        #ifndef __APPLE__
        int NotApple() { return 1; }
        #endif
        #ifdef __APPLE__
        int MacFirst() { return 1; }
        #else
        int MacFirst() { return 2; }
        #endif
        #if defined(_WIN32) && defined(EXTRA)
        int Compound() { return 1; }
        #endif
        """)
    keys = [f.key for f in parity.scan_windows_only_blocks(mini)]
    assert "src/feature.cpp|int OnlyWindows() { return 1; }|1" in keys
    assert "src/feature.cpp|int NotApple() { return 1; }|1" in keys
    assert "src/feature.cpp|int Compound() { return 1; }|1" in keys
    assert not any("BothA" in k or "MacFirst" in k for k in keys)


def test_compound_and_multiline_windows_conditions_are_windows_only(mini: Path):
    # Review finding on PR #517: `defined(_WIN32) && X` is still Windows-only.
    _write(mini, "src/feature.cpp", """
        #if defined(_WIN32) && \\
            defined(EXTRA)
        int SplitHeader() { return 1; }
        #endif
        #if (EXTRA) && !defined(__APPLE__)
        int NotAppleAndExtra() { return 1; }
        #endif
        #if !defined(_WIN32) && !defined(__APPLE__)
        int LinuxOnly() { return 1; }
        #endif
        #if defined(_WIN32) || defined(__APPLE__)
        int Both() { return 1; }
        #endif
        """)
    keys = [f.key for f in parity.scan_windows_only_blocks(mini) if f.key.startswith("src/feature.cpp")]
    assert keys == [
        "src/feature.cpp|int SplitHeader() { return 1; }|1",
        "src/feature.cpp|int NotAppleAndExtra() { return 1; }|1",
    ]


def test_call_under_compound_windows_condition_is_not_a_mac_call(mini: Path):
    main = mini / "src/main.cpp"
    main.write_text(main.read_text(encoding="utf-8") +
                    "#if defined(_WIN32) && AURA_BUILD_DIAGNOSTICS\nvoid Run() { PumpDefinedOnlyStep(state); }\n#endif\n",
                    encoding="utf-8")
    keys = [f.key for f in parity.scan_frame_loop(mini, parity.mac_call_text(mini))]
    assert "PumpDefinedOnlyStep" in keys


def test_mac_stubs_are_found_from_cmake(mini: Path):
    _write(mini, "CMakeLists.txt", """
        list(APPEND APP_SOURCES src/Common.cpp src/CommonStub.cpp src/platform/guarded_unsupported.cpp)
        if(WIN32)
            list(APPEND APP_SOURCES src/WinOnlyStub.cpp)
        elseif(APPLE)
            list(APPEND APP_SOURCES
                src/MacEngineStub.cpp
            )
        endif()
        if(NOT FEATURE AND NOT APPLE)
            list(APPEND APP_SOURCES src/OtherStub.cpp)
        endif()
        """)
    _write(mini, "src/platform/guarded_unsupported.cpp", "#include \"x.h\"\n#ifndef _WIN32\nint f(){return 0;}\n#endif\n")
    _write(mini, "src/CommonStub.cpp", "int g(){return 0;}\n")
    keys = [f.key for f in parity.scan_mac_stubs(mini)]
    assert keys == ["src/MacEngineStub.cpp", "src/platform/guarded_unsupported.cpp"]


def test_mac_stubs_added_through_source_variables_are_found(mini: Path):
    # Review finding on PR #517: CMakeLists adds media_foundation_audio_unsupported.cpp
    # through ${AURO_MEDIA_FOUNDATION_AUDIO_SOURCE}.
    _write(mini, "CMakeLists.txt", """
        if(WIN32)
            set(DECODER_SOURCE src/platform/decoder_win32.cpp)
            set(PICKER_SOURCE src/platform/picker_win32.cpp)
        else()
            set(DECODER_SOURCE src/platform/decoder_unsupported.cpp) # comment
            set(PICKER_SOURCE src/platform/picker_std.cpp)
        endif()
        set(APP_SOURCES
            src/Main.cpp
            ${DECODER_SOURCE}
            ${PICKER_SOURCE}
        )
        """)
    keys = [f.key for f in parity.scan_mac_stubs(mini)]
    assert keys == ["src/platform/decoder_unsupported.cpp"]


def test_mac_audio_toolbox_replaces_the_media_foundation_stub():
    keys = {f.key for f in parity.scan_mac_stubs(ROOT)}
    assert "src/platform/media_foundation_audio_unsupported.cpp" not in keys
    coverage = {entry["key"]: entry for entry in json.loads(LEDGER.read_text(encoding="utf-8"))["items"]}
    backend = coverage["src/MediaFoundationAudioDecoder.h|namespace detail {|1"]
    assert backend["status"] == "aligned"
    assert "src/platform/media_foundation_audio_macos.cpp" in backend["mac"]


def test_incomplete_or_unknown_entries_fail(mini: Path):
    ledger = mini / "docs/platform/platform-parity-ledger.json"
    ledger.write_text(json.dumps({"schema": 1, "items": [
        {"kind": "frame-loop-call", "key": "FinishExit", "feature": "退出收尾", "status": "unknown"},
        {"kind": "frame-loop-call", "key": "PumpDefinedOnlyStep", "feature": "", "status": "pending",
         "card": "later"},
    ]}, ensure_ascii=False), encoding="utf-8")
    errors, _, _ = parity.check(mini, ledger)
    text = "\n".join(errors)
    assert "不允许 unknown" in text
    assert "缺 feature" in text
    assert "pending 要写 card" in text


def test_aligned_frame_loop_entry_must_name_a_live_mac_call(mini: Path):
    ledger = mini / "docs/platform/platform-parity-ledger.json"
    base = {"kind": "frame-loop-call", "feature": "x", "status": "aligned", "mac": "renderFrame"}
    ledger.write_text(json.dumps({"schema": 1, "items": [
        {**base, "key": "FinishExit", "macSymbol": "PumpSharedStep"},
        {**base, "key": "PumpDefinedOnlyStep", "macSymbol": "PumpCommentOnly"},
    ]}), encoding="utf-8")
    errors, _, _ = parity.check(mini, ledger)
    errors = [e for e in errors if "frame-loop-call" in e]
    assert len(errors) == 1 and "PumpCommentOnly" in errors[0]


def test_reasonless_not_needed_and_duplicate_entries_fail(mini: Path):
    ledger = mini / "docs/platform/platform-parity-ledger.json"
    entry = {"kind": "frame-loop-call", "key": "FinishExit", "feature": "退出收尾",
             "status": "mac-not-needed", "reason": ""}
    ledger.write_text(json.dumps({"schema": 1, "items": [
        entry, entry,
        {"kind": "frame-loop-call", "key": "PumpDefinedOnlyStep", "feature": "x",
         "status": "pending", "card": CARD},
    ]}, ensure_ascii=False), encoding="utf-8")
    errors, _, _ = parity.check(mini, ledger)
    text = "\n".join(errors)
    assert "要写 reason" in text and "重复登记" in text


def test_crlf_checkout_gives_the_same_keys(mini: Path):
    _write(mini, "src/feature.cpp", "#ifdef _WIN32\nint OnlyWindows() { return 1; }\n#endif\n")
    lf = [f.key for f in parity.scan_windows_only_blocks(mini)]
    path = mini / "src/feature.cpp"
    path.write_bytes(path.read_bytes().replace(b"\n", b"\r\n"))
    crlf = [f.key for f in parity.scan_windows_only_blocks(mini)]
    assert lf == crlf


def test_shared_anchor_must_remain_available_on_both_platforms(mini: Path):
    _write(mini, "src/shared.cpp", """
        #if defined(_WIN32) || defined(__APPLE__) // parity: shared
        DrawShared();
        #endif
        #ifdef _WIN32
        #if defined(_WIN32) || defined(__APPLE__) // parity: shared
        Hidden();
        #endif
        #endif
        #ifdef _WIN32 // parity: shared
        WindowsOnly();
        #endif
    """)
    hits = parity.scan_windows_only_blocks(mini)
    assert [f.key for f in hits if f.kind == "shared-block"] == ["src/shared.cpp|DrawShared();|1"]
    assert any(f.kind == "windows-only-block" and "WindowsOnly();" in f.key for f in hits)
