import contextlib
import importlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import behavior_regression_suite  # noqa: E402


class BehaviorRegressionSuiteTests(unittest.TestCase):
    def test_every_module_has_existing_contract_and_ctest_regex(self):
        self.assertGreaterEqual(len(behavior_regression_suite.MODULES), 10)
        for module in behavior_regression_suite.MODULES:
            self.assertTrue((ROOT / module.contract).exists(), module.contract)
            self.assertTrue(module.ctest_regex)
            self.assertNotIn("TBD", module.ctest_regex)

    def test_selects_one_module_or_all_modules(self):
        selected = behavior_regression_suite.selected_modules("search-query", False)
        self.assertEqual([module.key for module in selected], ["search-query"])

        all_selected = behavior_regression_suite.selected_modules(None, True)
        self.assertEqual(len(all_selected), len(behavior_regression_suite.MODULES))

    def test_playlist_mapping_uses_actual_ctest_target_casing(self):
        playlist = behavior_regression_suite.selected_modules("playlist-organization", False)[0]
        self.assertIn("TestPlaylistQuickBarMotion", playlist.ctest_regex)
        self.assertNotIn("TestPlaylistQuickbarMotion", playlist.ctest_regex)

    def test_scan_mapping_includes_pause_resume_contracts(self):
        scan = behavior_regression_suite.selected_modules("scan-indexing", False)[0]
        self.assertIn("TestScanPauseResume", scan.ctest_regex)
        self.assertIn("TestScanPauseResumeContract", scan.ctest_regex)

    def test_build_dir_defaults_to_worktree_debug_build(self):
        previous = os.environ.pop("ARIS_BUILD_DIR", None)
        try:
            importlib.reload(behavior_regression_suite)
            self.assertEqual((ROOT / "build_dbg").resolve(), behavior_regression_suite.BUILD_DIR)
        finally:
            if previous is not None:
                os.environ["ARIS_BUILD_DIR"] = previous
            importlib.reload(behavior_regression_suite)

    def test_build_dir_can_follow_active_worktree_environment(self):
        previous = os.environ.get("ARIS_BUILD_DIR")
        with tempfile.TemporaryDirectory() as temp_dir:
            expected = Path(temp_dir).resolve()
            try:
                os.environ["ARIS_BUILD_DIR"] = temp_dir
                importlib.reload(behavior_regression_suite)
                self.assertEqual(expected, behavior_regression_suite.BUILD_DIR)
            finally:
                if previous is None:
                    os.environ.pop("ARIS_BUILD_DIR", None)
                else:
                    os.environ["ARIS_BUILD_DIR"] = previous
                importlib.reload(behavior_regression_suite)

    def test_platform_mapping_includes_source_only_performance_gate(self):
        platform = behavior_regression_suite.selected_modules("platform-services", False)[0]
        self.assertIn("TestStage6PerformanceBaseline", platform.ctest_regex)
        self.assertIn("TestAudioPlaybackCursor", platform.ctest_regex)
        self.assertIn("TestAudioPlaybackInit", platform.ctest_regex)
        self.assertIn("TestAudioDataSourceFormat", platform.ctest_regex)
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("NAME TestStage6PerformanceBaseline", cmake)
        self.assertIn("stage-6-performance-baseline.json", cmake)

    def test_editor_handoff_maps_installer_only_on_windows(self):
        editor = behavior_regression_suite.selected_modules("editor-handoff", False)[0]
        self.assertEqual(
            "TestDawBridgeInstaller" in editor.ctest_regex,
            os.name == "nt",
        )

    def test_platform_process_launch_mapping_is_windows_only(self):
        platform = behavior_regression_suite.selected_modules("platform-services", False)[0]
        self.assertEqual(
            "TestPlatformProcessLaunch" in platform.ctest_regex,
            os.name == "nt",
        )
        source = (ROOT / "tools" / "behavior_regression_suite.py").read_text(
            encoding="utf-8"
        )
        self.assertIn(
            'PROCESS_LAUNCH_TEST = "|TestPlatformProcessLaunch" if os.name == "nt" else ""',
            source,
        )

    def test_platform_services_runs_diagnostic_file_lifecycle(self):
        platform = behavior_regression_suite.selected_modules("platform-services", False)[0]
        self.assertIn("TestDiagnosticFileLifecycle", platform.ctest_regex)
        cmake = (ROOT / "cmake" / "harken_search_behavior_tests.cmake").read_text(
            encoding="utf-8"
        )
        target = cmake.split("add_executable(TestDiagnosticFileLifecycle", 1)[1].split(
            ")", 1
        )[0]
        self.assertNotIn("EXCLUDE_FROM_ALL", target)

    def test_build_refreshes_cmake_graph_before_project_filter(self):
        source = (ROOT / "tools" / "behavior_regression_suite.py").read_text(
            encoding="utf-8"
        )
        configure = source.index('["cmake", "-S", str(ROOT), "-B", str(BUILD_DIR)]')
        project_filter = source.index('BUILD_DIR / f"{name}.vcxproj"')
        self.assertLess(configure, project_filter)


class FullRunTests(unittest.TestCase):
    """The pre-release run must never lose, hide or misreport a registered test."""

    def setUp(self):
        self.suite = behavior_regression_suite

    def outcome(self, name, status, reason=""):
        return self.suite.TestOutcome(name, status, reason)

    def report(self, registered, outcomes, **extra):
        return self.suite.FullReport(
            commit="abc123", dirty=False, system="TestOS", config="Release",
            build_dir="build", started="now", seconds=60, registered=registered,
            outcomes=outcomes, **extra,
        )

    def test_junit_statuses_and_control_characters(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            path = Path(temp_dir) / "ctest.xml"
            path.write_text(
                '<testsuite><testcase name="A" time="1.5" status="run"/>'
                '<testcase name="B" time="0" status="fail"><failure message="Timeout"/>'
                "<system-out>line one\nbad \x1b[31m byte</system-out></testcase>"
                '<testcase name="C" status="notrun"><skipped message="Unable to find executable"/></testcase>'
                '<testcase name="D" status="disabled"/></testsuite>',
                encoding="utf-8",
            )
            results = self.suite.read_junit(path)
        self.assertEqual(
            {"A": "passed", "B": "failed", "C": "not_run", "D": "not_run"},
            {name: item.status for name, item in results.items()},
        )
        self.assertEqual("Timeout", results["B"].reason)
        self.assertEqual("line one", results["B"].tail[0])
        self.assertEqual("Unable to find executable", results["C"].reason)
        self.assertEqual("disabled", results["D"].reason)

    def test_test_without_a_result_is_not_run(self):
        outcomes = self.suite.classify(["A", "B"], {"A": self.outcome("A", "passed")}, {}, [])
        self.assertEqual(["passed", "not_run"], [item.status for item in outcomes])
        self.assertFalse(self.report(["A", "B"], outcomes).ok)

    def test_stale_program_cannot_pass_after_a_failed_build(self):
        outcomes = self.suite.classify(
            ["A"], {"A": self.outcome("A", "passed")}, {"A": {"TestA"}}, ["TestA"]
        )
        self.assertEqual("not_run", outcomes[0].status)
        self.assertIn("TestA", outcomes[0].reason)

    def test_report_lists_every_failed_and_not_run_test(self):
        outcomes = [
            self.outcome("Good", "passed"),
            self.outcome("Broken", "failed", "Failed"),
            self.outcome("Missing", "not_run", "Unable to find executable"),
        ]
        report = self.report(["Good", "Broken", "Missing"], outcomes)
        text = self.suite.render_report(report)
        self.assertFalse(report.ok)
        for expected in (
            "没有全部通过", "`abc123`", "| 登记 | 3 |", "| 通过 | 1 |", "| 失败 | 1 |",
            "| 未运行 | 1 |", "对得上", "- `Broken`：Failed",
            "- `Missing`：Unable to find executable",
        ):
            self.assertIn(expected, text)

    def test_only_a_complete_green_run_is_ok(self):
        good = [self.outcome("A", "passed")]
        self.assertTrue(self.report(["A"], good).ok)
        self.assertFalse(self.report([], []).ok)
        self.assertFalse(self.report(["A", "B"], good).ok)
        self.assertFalse(self.report(["A"], good, problems=["x"]).ok)

    def test_programs_are_matched_by_exact_path(self):
        programs = [
            self.suite.Program("TestTimeStretch", "/b/TestTimeStretch"),
            self.suite.Program("TestTimeStretch2", "/b/TestTimeStretch2"),
            self.suite.Program("Helper", "/b/Helper"),
        ]
        with tempfile.TemporaryDirectory() as temp_dir:
            child = Path(temp_dir) / "child"
            child.mkdir()
            (Path(temp_dir) / "CTestTestfile.cmake").write_text(
                'add_test(One "/b/TestTimeStretch")\n'
                'add_test([=[Two words]=] "/b/TestTimeStretch2" "--x")\n'
                'add_test(Script "/usr/bin/python3" "/s/t.py" "/b/Helper")\n'
                'subdirs("child")\n',
                encoding="utf-8",
            )
            (child / "CTestTestfile.cmake").write_text(
                'add_test(Env "/usr/bin/python3" "/s/e.py")\n'
                'set_tests_properties(Env PROPERTIES  ENVIRONMENT "TOOL=/b/Helper;X=1")\n',
                encoding="utf-8",
            )
            used = self.suite.test_programs(self.suite.ctest_files(Path(temp_dir)), programs)
        self.assertEqual(
            {
                "One": {"TestTimeStretch"},
                "Two words": {"TestTimeStretch2"},
                "Script": {"Helper"},
                "Env": {"Helper"},
            },
            used,
        )

    def test_full_target_covers_every_test_program(self):
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn(f"add_custom_target({self.suite.FULL_TARGET})", cmake)
        self.assertIn(
            f"add_dependencies({self.suite.FULL_TARGET} ${{{self.suite.FULL_PROGRAMS_OPTION}}})", cmake
        )

    def test_files_inside_a_mac_application_depend_on_the_application(self):
        programs = [self.suite.Program("App", "/b/App.app/Contents/MacOS/App")]
        with tempfile.TemporaryDirectory() as temp_dir:
            path = Path(temp_dir) / "CTestTestfile.cmake"
            path.write_text(
                'add_test(Icon "/bin/test" "-s" "/b/App.app/Contents/Resources/App.icns")\n'
                'add_test(Other "/bin/test" "-s" "/b/App.application/x")\n',
                encoding="utf-8",
            )
            used = self.suite.test_programs([path], programs)
        self.assertEqual({"Icon": {"App"}, "Other": set()}, used)

    def test_release_keeps_assertions_in_test_sources(self):
        """The registered self-check must exist, and the header must do its job."""

        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("add_test(NAME TestAssertionsEnabled COMMAND TestAssertionsEnabled)", cmake)
        self.assertIn("/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/keep_assertions.h", cmake)
        header = (ROOT / "tests" / "keep_assertions.h").read_text(encoding="utf-8")
        self.assertIn("#undef NDEBUG", header)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ctest"), "needs CMake")
    def test_real_ctest_run_reports_a_broken_test_and_a_program_that_does_not_build(self):
        """Run the real command line against a tiny project with known defects."""

        def project(broken_exit, uncompilable):
            return (
                "cmake_minimum_required(VERSION 3.16)\nproject(Tiny C)\nenable_testing()\n"
                # Waits for a key press, as some existing tests do.
                'file(WRITE "${CMAKE_BINARY_DIR}/ok.c" '
                '"#include <stdio.h>\\nint main(void){getchar();return 0;}\\n")\n'
                f'file(WRITE "${{CMAKE_BINARY_DIR}}/bad.c" "int main(void){{return {broken_exit};}}\\n")\n'
                f'file(WRITE "${{CMAKE_BINARY_DIR}}/nc.c" "{uncompilable}\\n")\n'
                'add_executable(TestOk EXCLUDE_FROM_ALL "${CMAKE_BINARY_DIR}/ok.c")\n'
                'add_executable(TestBad EXCLUDE_FROM_ALL "${CMAKE_BINARY_DIR}/bad.c")\n'
                'add_executable(TestNoCompile EXCLUDE_FROM_ALL "${CMAKE_BINARY_DIR}/nc.c")\n'
                "add_test(NAME Ok COMMAND TestOk)\nadd_test(NAME Bad COMMAND TestBad)\n"
                "add_test(NAME NoCompile COMMAND TestNoCompile)\n"
                # A program no test uses must not be built: it could not succeed here.
                'add_executable(Unrelated EXCLUDE_FROM_ALL "${CMAKE_BINARY_DIR}/missing.c")\n'
                'set_source_files_properties("${CMAKE_BINARY_DIR}/missing.c" PROPERTIES GENERATED TRUE)\n'
                f"if({self.suite.FULL_PROGRAMS_OPTION})\n"
                f"add_custom_target({self.suite.FULL_TARGET})\n"
                f"add_dependencies({self.suite.FULL_TARGET} ${{{self.suite.FULL_PROGRAMS_OPTION}}})\n"
                "endif()\n"
            )

        script = (ROOT / "tools" / "behavior_regression_suite.py").read_text(encoding="utf-8")
        environment = {key: value for key, value in os.environ.items() if key != "ARIS_BUILD_DIR"}
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) if sys.version_info >= (3, 10) \
                else tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir).resolve()
            (root / "tools").mkdir()
            (root / "tools" / "behavior_regression_suite.py").write_text(script, encoding="utf-8")

            def run(broken_exit, uncompilable):
                (root / "CMakeLists.txt").write_text(
                    project(broken_exit, uncompilable), encoding="utf-8"
                )
                keyboard, nobody_types = os.pipe()  # stays open and silent, like a terminal
                try:
                    result = subprocess.run(
                        [sys.executable, str(root / "tools" / "behavior_regression_suite.py"),
                         "--full", "--build-dir", str(root / "out"),
                         "--report-dir", str(root / "report")],
                        env=environment, stdin=keyboard, capture_output=True, text=True,
                        encoding="utf-8", errors="replace", timeout=900,
                    )
                finally:
                    os.close(keyboard)
                    os.close(nobody_types)
                report = json.loads((root / "report" / "report.json").read_text(encoding="utf-8"))
                return result, report

            good = "int main(void){return 0;}"
            result, report = run(0, good)
            self.assertEqual(0, result.returncode, result.stdout + result.stderr)
            self.assertEqual(
                {"registered": 3, "passed": 3, "failed": 0, "not_run": 0}, report["counts"]
            )

            # The old TestNoCompile program from the green run is still on disk here.
            result, report = run(7, "this does not compile")
            self.assertEqual(1, result.returncode, result.stdout + result.stderr)
            self.assertEqual(
                {"registered": 3, "passed": 1, "failed": 1, "not_run": 1}, report["counts"]
            )
            self.assertEqual(
                {"Ok": "passed", "Bad": "failed", "NoCompile": "not_run"},
                {item["name"]: item["status"] for item in report["tests"]},
            )
            self.assertEqual(["TestNoCompile"], report["failedTargets"])

    def test_build_directory_of_another_type_is_refused(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            (Path(temp_dir) / "CMakeCache.txt").write_text(
                "CMAKE_BUILD_TYPE:STRING=Debug\nCMAKE_GENERATOR:INTERNAL=Ninja\n", encoding="utf-8"
            )
            previous = self.suite.BUILD_DIR, self.suite.CONFIG
            try:
                self.suite.BUILD_DIR = Path(temp_dir)
                self.suite.CONFIG = "Debug"
                self.assertTrue(self.suite.build_dir_matches_config())
                self.suite.CONFIG = "Release"
                cache = Path(temp_dir) / "CMakeCache.txt"
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertFalse(self.suite.build_dir_matches_config())
                    # An empty type is not Release either.
                    cache.write_text(
                        "CMAKE_BUILD_TYPE:STRING=\nCMAKE_GENERATOR:INTERNAL=Ninja\n", encoding="utf-8"
                    )
                    self.assertFalse(self.suite.build_dir_matches_config())
                cache.write_text(
                    "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release\n"
                    "CMAKE_GENERATOR:INTERNAL=Ninja Multi-Config\n", encoding="utf-8"
                )
                self.assertTrue(self.suite.build_dir_matches_config())
            finally:
                self.suite.BUILD_DIR, self.suite.CONFIG = previous

    def test_full_run_refuses_a_partial_selection(self):
        previous = sys.argv
        sys.argv = ["suite", "--full", "--module", "search-query"]
        try:
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as caught:
                self.suite.main()
        finally:
            sys.argv = previous
        self.assertEqual(2, caught.exception.code)


if __name__ == "__main__":
    unittest.main()
