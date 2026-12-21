#!/usr/bin/env python3
"""List or run Aris behavior-contract regression tests.

`--full` is the pre-release run: it builds and runs every registered CTest test
in Release and writes one report. The same command works on Windows and macOS.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ElementTree
from dataclasses import dataclass, field
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BUILD_DIR = Path(os.environ.get("ARIS_BUILD_DIR", ROOT / "build_dbg")).resolve()
CONFIG = "Debug"
FULL_BUILD_DIR = ROOT / "build_release"
FULL_TARGET = "HarkenFullTestPrograms"
FULL_PROGRAMS_OPTION = "HARKEN_FULL_TEST_PROGRAMS"
PYTHON = sys.executable
DAW_BRIDGE_INSTALLER_TEST = "|TestDawBridgeInstaller" if os.name == "nt" else ""
PROCESS_LAUNCH_TEST = "|TestPlatformProcessLaunch" if os.name == "nt" else ""


@dataclass(frozen=True)
class BehaviorModule:
    key: str
    contract: str
    ctest_regex: str
    diagnostics: str


MODULES = [
    BehaviorModule("search-query", "docs/behavior/modules/search-query.md", "TestSearchSemanticMatrix|TestSearchQueryTrigram|TestSearchRecall|TestThesaurusBidirectional", "SearchLane coverage assertion"),
    BehaviorModule("search-execution", "docs/behavior/modules/search-execution.md", "TestDbSearchFacets|TestTrigramE2E|TestBrowserSearch|TestFuzzySearchPrd", "Database.searchFiles duration and lane assertions"),
    BehaviorModule("scan-indexing", "docs/behavior/modules/scan-indexing.md", "TestScanRenameQa|TestBackfillRecoveryWorker|TestScanWaveformCacheContract|TestScanPauseResume|TestScanPauseResumeContract", "Scan pause/resume, rollback, and flush integrity assertions"),
    BehaviorModule("similar-sounds", "docs/behavior/modules/similar-sounds.md", "TestSimilaritySearch|TestFeatureExtractor|TestSimilarityWorkflow|TestSimilarityQueryService|TestSimilarSoundsWindowContract|TestLocalization", "visual/listening review remains human-only"),
    BehaviorModule("waveform", "docs/behavior/modules/waveform.md", "TestScanWaveformCacheContract|TestWaveformPresentationPolicy|TestImportPrecomputeWaveform", "MiniWave and scan-cache runtime assertions"),
    BehaviorModule("cover", "docs/behavior/modules/cover.md", "TestCoverPathNorm|TestCoverLaneOrder|TestCoverClickPerf|TestCoverDiagnostics", "CoverLane / Cover.TextureUploaded runtime assertions"),
    BehaviorModule("playback-library-lifecycle", "docs/behavior/modules/playback-library-lifecycle.md", "TestSwitchDatabaseBoundary|TestStartupReconciliation|TestOggPlaybackSupport", "Audio.loadFile and switch-stage diagnostics"),
    BehaviorModule("audioengine", "docs/behavior/modules/audioengine.md", "TestOggPlaybackSupport|TestWmaDecodeSupport|TestCenterSense|TestTimeStretch|TestTimeStretch2|TestChannelRoutingSettings|TestMultichannelMeter|TestProcessedFileExport|TestSingleChannelExport|TestSilenceSkipGate", "Audio.loadFile / export / device-switch diagnostics assertions"),
    BehaviorModule("ui-orchestration", "docs/behavior/modules/ui-orchestration.md", "TestSearchWorkspace|TestSidebarOrder|TestResultActionMenuModel|TestShortcutPresets|TestSwitchDatabaseBoundary|TestUserActionLog", "selection / shortcut / menu / user-action-log orchestration assertions"),
    BehaviorModule("folder-browser", "docs/behavior/modules/folder-browser.md", "TestBrowserSearch|TestOpenWith", "browser no-DB audition, system-tree routing, and browser-path handoff assertions"),
    BehaviorModule("metadata-tags", "docs/behavior/modules/metadata-tags.md", "TestMetadataFields|TestTagSystem|TestTagVocabularyMapper|TestMultiTabSync", "metadata patch success/rejection diagnostics assertions"),
    BehaviorModule("playlist-organization", "docs/behavior/modules/playlist-organization.md", "TestSubPlaylists|TestPlaylistFolderTree|TestSetPlaylistParent|TestPlaylistQuickBarMotion", "playlist parent success/reject diagnostics assertions"),
    BehaviorModule("delivery-export", "docs/behavior/modules/delivery-export.md", "TestExportRegionPreserve|TestProcessedFileExport|TestVoiceDeliveryAcceptance", "export start/completion/failure diagnostics assertions"),
    BehaviorModule("editor-handoff", "docs/behavior/modules/editor-handoff.md", f"TestSendToTargetSurfaceModel|TestCubaseDirectInsertContract|TestResultActionMenuModel|TestSendToTargetUiContract{DAW_BRIDGE_INSTALLER_TEST}", "editor-handoff capability/preflight/history truth plus Steinberg direct-insert adapter diagnostics/assertions"),
    BehaviorModule("settings-startup", "docs/behavior/modules/settings-startup.md", "TestAppSettingsDefaults|TestOutputDeviceComboItem|TestStartupReconciliation|TestProductEdition|TestSettingsEncryption|TestFeatureManifest", "startup branch diagnostics source-contract assertions"),
    BehaviorModule("database-cache-architecture", "docs/behavior/modules/database-cache-architecture.md", "TestDatabaseFeatures|TestStartupReconciliation|TestScanWaveformCacheContract|TestSearchWorkspace|TestUserActionLog|TestExportRegionPreserve", "DB package metrics, sidecar cache state, current workspace/action/export evidence; durable snapshot/activity DB remains follow-up"),
    BehaviorModule("coverwall-lab", "docs/behavior/modules/coverwall-lab.md", "TestCoverWallLabContract", "GUI visual smoke remains human-required"),
    BehaviorModule("cover-replacement-foundation", "docs/behavior/modules/cover-replacement-foundation.md", "TestCoverReplacementFoundation", "replacement identity/storage contract remains stable before wider integration"),
    BehaviorModule("cover-replacement-browse-surface", "docs/behavior/modules/cover-replacement-browse-surface.md", "TestCoverBrowseSurfaceState|TestDatabaseFeatures|TestCoverClickPerf|TestBackgroundIoPolicy", "folder-tree scope, slider stability, and preview parity still require additional targeted/manual proof after baseline regression"),
    BehaviorModule("cover-replacement-retirement", "docs/behavior/modules/cover-replacement-retirement.md", "TestCoverReplacementFoundation|TestCoverReplacementIntegration|TestDatabaseFeatures|TestBackgroundIoPolicy", "integrated retirement probe on harness_multi must prove no-filter / keyword / path / cover prime-repeat, preview parity, rollback, rebuild, and legacy fallback audit after each retirement cut"),
    BehaviorModule(
        "platform-services",
        "docs/behavior/modules/platform-services.md",
        f"TestStage6PlatformBoundary|TestStage6PerformanceBaseline|TestBehaviorContractCheck|TestMetadataReaderPathEncoding|TestMetadataReaderContentEncoding|TestUtilsTextEncoding|TestMediaFoundationHeaderSelfContained|TestAudioPlaybackCursor|TestAudioPlaybackInit|TestAudioDataSourceFormat|TestDiagnosticFileLifecycle{PROCESS_LAUNCH_TEST}",
        "platform ledger additions, native-type leakage, and performance-baseline drift",
    ),
]


def selected_modules(module: str | None, all_modules: bool) -> list[BehaviorModule]:
    if all_modules:
        return MODULES
    if module is None:
        return []
    matches = [item for item in MODULES if item.key == module]
    if not matches:
        known = ", ".join(item.key for item in MODULES)
        raise SystemExit(f"Unknown module `{module}`. Known modules: {known}")
    return matches


def list_modules(modules: list[BehaviorModule] | None = None) -> None:
    for item in modules or MODULES:
        print(f"{item.key}")
        print(f"  contract: {item.contract}")
        print(f"  ctest:    {item.ctest_regex}")
        print(f"  diag:     {item.diagnostics}")


def run_command(command: list[str], env: dict[str, str] | None = None) -> int:
    print("Running:", " ".join(command))
    # Some tests end with "press Enter"; without input they finish instead of waiting.
    result = subprocess.run(command, cwd=str(ROOT), text=True, env=env, stdin=subprocess.DEVNULL)
    return result.returncode


def run_pregates() -> int:
    commands = [
        [PYTHON, str(ROOT / "tools" / "behavior_contract_check.py")],
        [PYTHON, str(ROOT / "tools" / "graphify_auto_refresh.py"), "--once"],
    ]
    for command in commands:
        code = run_command(command)
        if code != 0:
            return code
    return 0


def module_targets(modules: list[BehaviorModule]) -> list[str]:
    ordered: list[str] = []
    seen: set[str] = set()
    for item in modules:
        for name in item.ctest_regex.split("|"):
            if name and name not in seen:
                seen.add(name)
                ordered.append(name)
    return ordered


def build_targets(targets: list[str]) -> int:
    request_file_api()
    code = run_command(["cmake", "-S", str(ROOT), "-B", str(BUILD_DIR)])
    if code != 0:
        return code
    known = {program.target for program in built_programs()}
    buildable = [
        name for name in targets
        if name in known or (BUILD_DIR / f"{name}.vcxproj").exists()
    ]
    if not buildable:
        return 0
    command = [
        "cmake",
        "--build",
        str(BUILD_DIR),
        "--config",
        CONFIG,
        "--target",
        *buildable,
    ]
    if uses_msbuild():
        command += ["--", "/m:1"]
    return run_command(command)


def executable_path(test_name: str) -> Path:
    name = f"{test_name}.exe" if os.name == "nt" else test_name
    per_config = BUILD_DIR / CONFIG / name
    single_config = BUILD_DIR / name
    return single_config if single_config.is_file() and not per_config.is_file() else per_config


def executable_missing(test_name: str) -> bool:
    return not executable_path(test_name).exists()


def run_registered_ctest(test_name: str, env: dict[str, str] | None = None) -> int:
    command = [
        "ctest",
        "--test-dir",
        str(BUILD_DIR),
        "-C",
        CONFIG,
        "-R",
        f"^{test_name}$",
        "--output-on-failure",
    ]
    return run_command(command, env=env)


def run_built_executable(test_name: str, env: dict[str, str] | None = None) -> int:
    exe_path = executable_path(test_name)
    if not exe_path.exists():
        print(f"Missing built executable fallback: {exe_path}")
        return 3
    return run_command([str(exe_path)], env=env)


def run_modules(modules: list[BehaviorModule]) -> int:
    if not BUILD_DIR.exists():
        print(f"Build directory missing: {BUILD_DIR}")
        print(f"Build the {CONFIG} test targets before running behavior regression.")
        return 2
    if not build_dir_matches_config():
        return 2
    targets = module_targets(modules)
    if any(executable_missing(name) for name in targets):
        code = build_targets(targets)
        if code != 0:
            return code
    known_tests = ctest_names()
    for item in modules:
        names = [name for name in item.ctest_regex.split("|") if name]
        missing = [
            name for name in names
            if name not in known_tests and executable_missing(name)
        ]
        if missing:
            print(f"{item.key}: mapped test target(s) missing from both CTest and built executables: {', '.join(missing)}")
            return 3
        env = None
        if item.key == "cover-replacement-retirement":
            env = os.environ.copy()
            env["AURA_TEST_DATABASE_FEATURES_CASE"] = "cover_tile_membership"
        for name in names:
            code = (
                run_registered_ctest(name, env=env)
                if name in known_tests
                else run_built_executable(name, env=env)
            )
            if code != 0:
                return code
    return 0


def ctest_names() -> set[str]:
    result = subprocess.run(
        ["ctest", "--test-dir", str(BUILD_DIR), "-C", CONFIG, "-N"],
        cwd=str(ROOT),
        text=True,
        capture_output=True,
    )
    if result.returncode != 0:
        return set()
    names: set[str] = set()
    for line in result.stdout.splitlines():
        if ":" not in line or "Test" not in line:
            continue
        name = line.rsplit(":", 1)[-1].strip()
        if name:
            names.add(name)
    return names


# --- Full pre-release run -------------------------------------------------


@dataclass(frozen=True)
class Program:
    """An executable the build produces, as reported by the CMake file API."""

    target: str
    path: str


@dataclass
class TestOutcome:
    name: str
    status: str  # "passed", "failed" or "not_run"
    reason: str = ""
    seconds: float = 0.0
    tail: list[str] = field(default_factory=list)


@dataclass
class FullReport:
    commit: str
    dirty: bool
    system: str
    config: str
    build_dir: str
    started: str
    seconds: float
    registered: list[str]
    outcomes: list[TestOutcome]
    failed_targets: list[str] = field(default_factory=list)
    problems: list[str] = field(default_factory=list)

    def named(self, status: str) -> list[TestOutcome]:
        return [item for item in self.outcomes if item.status == status]

    @property
    def balanced(self) -> bool:
        return sorted(self.registered) == sorted(item.name for item in self.outcomes)

    @property
    def ok(self) -> bool:
        return (
            bool(self.registered)
            and self.balanced
            and not self.problems
            and len(self.named("passed")) == len(self.registered)
        )


def cache_value(name: str) -> str:
    cache = BUILD_DIR / "CMakeCache.txt"
    if not cache.is_file():
        return ""
    match = re.search(
        rf"^{re.escape(name)}:[A-Z]+=(.*)$",
        cache.read_text(encoding="utf-8", errors="replace"),
        re.MULTILINE,
    )
    return match.group(1).strip() if match else ""


def build_dir_matches_config() -> bool:
    """A Ninja or Makefile build has one fixed type; -C/--config cannot change it."""

    existing_type = cache_value("CMAKE_BUILD_TYPE")
    if (
        not (BUILD_DIR / "CMakeCache.txt").is_file()
        or cache_value("CMAKE_CONFIGURATION_TYPES")
        or uses_msbuild()
        or existing_type == CONFIG
    ):
        return True
    print(
        f"{BUILD_DIR} has build type `{existing_type or 'none'}`, not {CONFIG}; "
        "choose another --build-dir."
    )
    return False


def uses_msbuild() -> bool:
    return cache_value("CMAKE_GENERATOR").startswith("Visual Studio")


def request_file_api() -> None:
    query = BUILD_DIR / ".cmake" / "api" / "v1" / "query"
    query.mkdir(parents=True, exist_ok=True)
    (query / "codemodel-v2").touch()


def built_programs() -> list[Program]:
    reply = BUILD_DIR / ".cmake" / "api" / "v1" / "reply"
    indexes = sorted(reply.glob("index-*.json"))
    if not indexes:
        return []
    index = json.loads(indexes[-1].read_text(encoding="utf-8"))
    codemodel = index.get("reply", {}).get("codemodel-v2", {})
    if "jsonFile" not in codemodel:
        return []
    model = json.loads((reply / codemodel["jsonFile"]).read_text(encoding="utf-8"))
    programs: list[Program] = []
    for configuration in model["configurations"]:
        if configuration["name"] not in ("", CONFIG):
            continue
        for entry in configuration["targets"]:
            target = json.loads((reply / entry["jsonFile"]).read_text(encoding="utf-8"))
            if target["type"] != "EXECUTABLE":
                continue
            # The first artifact is the program; the others are .pdb/.lib side products.
            path = Path(target["artifacts"][0]["path"])
            if not path.is_absolute():
                path = BUILD_DIR / path
            programs.append(Program(target["name"], path.as_posix()))
    return programs


def ctest_files(directory: Path) -> list[Path]:
    path = directory / "CTestTestfile.cmake"
    if not path.is_file():
        return []
    files = [path]
    for child in re.findall(
        r'^subdirs\("?(.*?)"?\)$', path.read_text(encoding="utf-8"), re.MULTILINE
    ):
        files += ctest_files(directory / child)
    return files


def test_programs(files: list[Path], programs: list[Program]) -> dict[str, set[str]]:
    """Map every registered test to the build targets its command or environment names."""

    def fold(text: str) -> str:
        text = text.replace("\\\\", "/").replace("\\", "/")
        return text.casefold() if os.name == "nt" else text

    # A macOS application counts as a whole: tests also read files inside the bundle.
    known = {
        fold(program.path.split(".app/Contents/MacOS/")[0] + ".app"
             if ".app/Contents/MacOS/" in program.path else program.path): program.target
        for program in programs
    }
    pattern = re.compile(
        "(?:" + "|".join(re.escape(path) for path in sorted(known, key=len, reverse=True))
        + r")(?![\w.-])"
    ) if known else None
    used: dict[str, set[str]] = {}
    for path in files:
        for line in path.read_text(encoding="utf-8").splitlines():
            match = re.match(
                r"\s*(?:add_test|set_tests_properties)\((?:\[(=*)\[(.*?)\]\1\]|\"(.*?)\"|(\S+))\s", line
            )
            if not match:
                continue
            name = match.group(2) or match.group(3) or match.group(4)
            targets = used.setdefault(name, set())
            if pattern:
                targets.update(known[hit] for hit in pattern.findall(fold(line)))
    return used


def registered_tests() -> list[str]:
    result = subprocess.run(
        ["ctest", "--test-dir", str(BUILD_DIR), "-C", CONFIG, "--show-only=json-v1"],
        cwd=str(ROOT),
        capture_output=True,
    )
    if result.returncode != 0:
        print(result.stderr.decode("utf-8", errors="replace"))
        return []
    listing = json.loads(result.stdout.decode("utf-8", errors="replace"))
    return [item["name"] for item in listing.get("tests", [])]


def configure_full_build() -> int:
    if not build_dir_matches_config():
        return 2
    command = ["cmake", "-S", str(ROOT), "-B", str(BUILD_DIR)]
    if not (BUILD_DIR / "CMakeCache.txt").is_file():
        if os.name != "nt":
            command.append(f"-DCMAKE_BUILD_TYPE={CONFIG}")
            if shutil.which("ninja"):
                command += ["-G", "Ninja"]
        if sys.platform == "darwin":
            command.append("-DCMAKE_OSX_ARCHITECTURES=arm64")
    request_file_api()
    return run_command(command)


def select_full_programs(needed: list[str]) -> int:
    return run_command(
        ["cmake", "-S", str(ROOT), "-B", str(BUILD_DIR), f"-D{FULL_PROGRAMS_OPTION}={';'.join(needed)}"]
    )


def build_full(needed: list[str], jobs: int) -> tuple[bool, list[str]]:
    """Build every test program; return whether that worked and which targets failed."""

    base = ["cmake", "--build", str(BUILD_DIR), "--config", CONFIG, "--parallel", str(jobs)]
    keep_going = {"Ninja": ["--", "-k", "0"], "Unix Makefiles": ["--", "-k"]}.get(
        cache_value("CMAKE_GENERATOR"), []
    )
    if run_command([*base, "--target", FULL_TARGET, *keep_going]) == 0:
        return True, []
    # Find out which programs are affected. The others are already up to date.
    return False, [name for name in needed if run_command([*base, "--target", name]) != 0]


def read_junit(path: Path) -> dict[str, TestOutcome]:
    outcomes: dict[str, TestOutcome] = {}
    if not path.is_file():
        return outcomes
    # Test output may hold control characters XML 1.0 does not allow.
    text = path.read_text(encoding="utf-8", errors="replace")
    text = re.sub(r"[^\t\n\r\x20-\ud7ff\ue000-\ufffd\U00010000-\U0010ffff]", "?", text)
    for case in ElementTree.fromstring(text).iter("testcase"):
        raw = case.get("status", "")
        status = {"run": "passed", "fail": "failed"}.get(raw, "not_run")
        detail = case.find("failure") if status == "failed" else case.find("skipped")
        reason = (detail.get("message") or "") if detail is not None else ""
        if status == "not_run" and not reason:
            reason = raw or "no status reported"
        output = (case.findtext("system-out") or "").strip().splitlines()
        outcomes[case.get("name", "")] = TestOutcome(
            name=case.get("name", ""),
            status=status,
            reason=reason,
            seconds=float(case.get("time") or 0),
            tail=output[-12:] if status == "failed" else [],
        )
    return outcomes


def classify(
    registered: list[str],
    results: dict[str, TestOutcome],
    used: dict[str, set[str]],
    failed_targets: list[str],
) -> list[TestOutcome]:
    """Give every registered test exactly one outcome.

    A test whose program did not build is "not run" even if CTest started an older
    copy of that program: that result says nothing about the current code.
    """

    outcomes: list[TestOutcome] = []
    broken = set(failed_targets)
    for name in registered:
        unbuilt = sorted(used.get(name, set()) & broken)
        if unbuilt:
            outcomes.append(TestOutcome(name, "not_run", f"编译失败：{', '.join(unbuilt)}"))
        elif name in results:
            outcomes.append(results[name])
        else:
            outcomes.append(TestOutcome(name, "not_run", "ctest 没有给出这一项的结果"))
    return outcomes


def git_output(*arguments: str) -> str:
    result = subprocess.run(
        ["git", *arguments], cwd=str(ROOT), capture_output=True, text=True, encoding="utf-8"
    )
    return result.stdout.strip() if result.returncode == 0 else ""


def render_report(report: FullReport) -> str:
    passed, failed, not_run = (report.named(key) for key in ("passed", "failed", "not_run"))
    lines = [
        "# 发布前全量跑测报告",
        "",
        f"**结论：{'全部通过' if report.ok else '没有全部通过'}**",
        "",
        "| 项目 | 内容 |",
        "| --- | --- |",
        f"| 提交号 | `{report.commit or '读不到'}`{'（工作区有未提交改动）' if report.dirty else ''} |",
        f"| 系统 | {report.system} |",
        f"| 编译配置 | {report.config} |",
        f"| 构建目录 | `{report.build_dir}` |",
        f"| 开始时间 | {report.started} |",
        f"| 用时 | {report.seconds / 60:.1f} 分钟 |",
        f"| 登记 | {len(report.registered)} |",
        f"| 通过 | {len(passed)} |",
        f"| 失败 | {len(failed)} |",
        f"| 未运行 | {len(not_run)} |",
        f"| 数量核对 | {len(passed)} + {len(failed)} + {len(not_run)} = "
        f"{len(report.outcomes)}，登记 {len(report.registered)}，"
        f"{'对得上' if report.balanced else '对不上'} |",
        "",
    ]
    if report.problems:
        lines += ["## 跑测本身的问题", "", *(f"- {item}" for item in report.problems), ""]
    if report.failed_targets:
        lines += ["## 没编译出来的程序", "", *(f"- `{item}`" for item in report.failed_targets), ""]
    for title, items in (("失败", failed), ("未运行", not_run)):
        lines += [f"## {title}（{len(items)}）", ""]
        lines += [f"- `{item.name}`：{item.reason or '没有说明'}" for item in items] or ["无"]
        lines.append("")
    if any(item.tail for item in failed):
        lines += ["## 失败项的输出末尾", ""]
        for item in failed:
            if item.tail:
                lines += [f"### {item.name}", "", *(f"    {line}" for line in item.tail), ""]
    lines += [f"## 通过（{len(passed)}）", ""]
    lines += [f"- `{item.name}`（{item.seconds:.1f} 秒）" for item in passed] or ["无"]
    return "\n".join(lines) + "\n"


def write_report(report: FullReport, directory: Path) -> Path:
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / "report.md"
    path.write_text(render_report(report), encoding="utf-8")
    payload = {
        "ok": report.ok,
        "commit": report.commit,
        "dirty": report.dirty,
        "system": report.system,
        "config": report.config,
        "buildDir": report.build_dir,
        "started": report.started,
        "seconds": round(report.seconds, 1),
        "counts": {
            "registered": len(report.registered),
            **{key: len(report.named(key)) for key in ("passed", "failed", "not_run")},
        },
        "failedTargets": report.failed_targets,
        "problems": report.problems,
        "tests": [vars(item) for item in report.outcomes],
    }
    (directory / "report.json").write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return path


def run_full(report_dir: Path, jobs: int) -> int:
    began = time.time()
    started = time.strftime("%Y-%m-%d %H:%M:%S %z")
    code = configure_full_build()
    if code != 0:
        return code
    registered = registered_tests()
    if not registered:
        print("CTest has no registered tests; nothing was run.")
        return 3
    programs = built_programs()
    used = test_programs(ctest_files(BUILD_DIR), programs)
    needed = sorted(set().union(*used.values())) if used else []
    if not needed:
        print("Cannot tell which programs the registered tests start; nothing was run.")
        return 3
    code = select_full_programs(needed)
    if code != 0:
        return code
    problems: list[str] = []
    built, failed_targets = build_full(needed, jobs)
    if not built and not failed_targets:
        problems.append("第一遍整体编译报错，逐个重编又都成功，详见编译输出")

    report_dir.mkdir(parents=True, exist_ok=True)
    junit = report_dir / "ctest.xml"
    junit.unlink(missing_ok=True)
    ctest_code = run_command([
        "ctest", "--test-dir", str(BUILD_DIR), "-C", CONFIG,
        "--output-on-failure", "--output-junit", str(junit),
    ])
    try:
        results = read_junit(junit)
    except ElementTree.ParseError as error:
        results = {}
        problems.append(f"ctest 结果文件读不了：{error}")
    outcomes = classify(registered, results, used, failed_targets)
    if ctest_code != 0 and all(item.status == "passed" for item in outcomes):
        problems.append(f"ctest 返回 {ctest_code}，但没有列出失败项")
    report = FullReport(
        commit=git_output("rev-parse", "HEAD"),
        dirty=bool(git_output("status", "--porcelain", "--untracked-files=no")),
        system=f"{platform.system()} {platform.release()} {platform.machine()}",
        config=CONFIG,
        build_dir=str(BUILD_DIR),
        started=started,
        seconds=time.time() - began,
        registered=registered,
        outcomes=outcomes,
        failed_targets=failed_targets,
        problems=problems,
    )
    path = write_report(report, report_dir)
    print(
        f"登记 {len(registered)}，通过 {len(report.named('passed'))}，"
        f"失败 {len(report.named('failed'))}，未运行 {len(report.named('not_run'))}"
    )
    for item in [*report.named("failed"), *report.named("not_run")]:
        print(f"  {'失败' if item.status == 'failed' else '未运行'}  {item.name}  {item.reason}")
    print(f"报告：{path}")
    return 0 if report.ok else 1


def main() -> int:
    global BUILD_DIR, CONFIG
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="List behavior regression modules")
    parser.add_argument("--module", help="Select one module by key")
    parser.add_argument("--all", action="store_true", help="Select every behavior module")
    parser.add_argument("--run", action="store_true", help="Run pregates and selected ctest regexes")
    parser.add_argument(
        "--full", action="store_true",
        help="Pre-release run: build and run every registered CTest test and write a report",
    )
    parser.add_argument(
        "--config", choices=("Debug", "Release", "RelWithDebInfo"),
        help="Build configuration (default: Release with --full, otherwise Debug)",
    )
    parser.add_argument(
        "--build-dir", type=Path,
        help="Build directory (default: ARIS_BUILD_DIR, else build_release with --full, otherwise build_dbg)",
    )
    parser.add_argument(
        "--report-dir", type=Path,
        help="Where --full writes report.md, report.json and ctest.xml (default: <build dir>/full-test-report)",
    )
    parser.add_argument(
        "--jobs", type=int, default=os.cpu_count() or 1, help="Parallel build jobs for --full"
    )
    args = parser.parse_args()

    if args.full and (args.module or args.all or args.list):
        parser.error("--full runs every registered test; do not combine it with --module, --all or --list")
    if args.config or args.full:
        CONFIG = args.config or "Release"
    if args.build_dir:
        BUILD_DIR = args.build_dir.resolve()
    elif args.full and "ARIS_BUILD_DIR" not in os.environ:
        BUILD_DIR = FULL_BUILD_DIR.resolve()
    if args.full:
        report_dir = (args.report_dir or BUILD_DIR / "full-test-report").resolve()
        return run_full(report_dir, max(1, args.jobs))

    modules = selected_modules(args.module, args.all)
    if args.list or not args.run:
        list_modules(modules or None)
    if not args.run:
        return 0
    if not modules:
        print("Use --module <key> or --all with --run.")
        return 2
    code = run_pregates()
    if code != 0:
        return code
    return run_modules(modules)


if __name__ == "__main__":
    raise SystemExit(main())
