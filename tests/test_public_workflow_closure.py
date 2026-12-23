"""A public checkout must contain everything its workflows execute."""
from pathlib import Path
import re
import unittest

import yaml

from tools.public_repo_manifest import is_public_path, PUBLIC_GITHUB_PATHS

ROOT = Path(__file__).resolve().parents[1]
REQUIRED = {
    ".github/workflows/public-checks.yml",
    ".github/workflows/auto-merge.yml",
    ".github/workflows/qa-exe.yml",
    ".github/workflows/package-update.yml",
    ".github/workflows/settings-scroll-regression.yml",
    ".github/workflows/full-test.yml",
    ".github/workflows/pr-merge-notify.yml",
}


class PublicWorkflowClosureTests(unittest.TestCase):
    def test_development_and_delivery_workflows_are_exported(self):
        self.assertEqual(REQUIRED - set(PUBLIC_GITHUB_PATHS), set())

    def test_macos_pull_requests_build_app_and_run_core_tests(self):
        path = ROOT / ".github/workflows/public-checks.yml"
        workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        self.assertIn("pull_request", workflow["on"])
        job = workflow["jobs"]["macos-build"]
        self.assertEqual(job["runs-on"], "macos-15")
        self.assertNotIn("if", job)
        self.assertNotIn("needs", job)

        commands = [step.get("run", "") for step in job["steps"]]
        configure = next(command for command in commands if command.startswith("cmake -S"))
        self.assertIn("-DCMAKE_OSX_ARCHITECTURES=arm64", configure)
        build = next(command for command in commands if command.startswith("cmake --build"))
        core_tests = {"TestSettingsMigration", "TestPlatformFilesystem", "TestSearchQueryTrigram"}
        self.assertLessEqual(core_tests | {"HarkenSearch"}, set(build.split()))
        run = next(command for command in commands if "--output-junit core-tests.xml" in command)
        selection = re.search(r'-R "\^\(([^)]+)\)\$"', run)
        self.assertIsNotNone(selection)
        self.assertEqual(set(selection.group(1).split("|")), core_tests)
        self.assertIn("--no-tests=error", run)

    def test_executed_repository_files_survive_public_export(self):
        missing = []
        for workflow in PUBLIC_GITHUB_PATHS:
            if not workflow.startswith(".github/workflows/"):
                continue
            text = (ROOT / workflow).read_text(encoding="utf-8").replace("\\", "/")
            for name in re.findall(r"(?:tools|scripts|tests)/[A-Za-z0-9_./-]+\.(?:py|ps1|mjs|json)", text):
                if not (ROOT / name).is_file() or not is_public_path(name):
                    missing.append(f"{workflow} requires absent public file {name}")
        self.assertEqual(missing, [])

    def test_public_qa_has_a_shipppable_checklist(self):
        path = "docs/manual/QA_CHECKLIST.md"
        self.assertTrue((ROOT / path).is_file())
        self.assertTrue(is_public_path(path))
        self.assertTrue(is_public_path("scripts/package_qa_exe.ps1"))


if __name__ == "__main__":
    unittest.main()
