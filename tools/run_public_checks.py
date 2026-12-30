"""Run the source checks available in an independent public checkout."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TESTS = (
    "tests/test_slack_notification_workflow.py",
    "scripts/tests/test_slack_notify.py",
    "tests/test_public_workflow_closure.py",
    "tests/test_inner_source_gates_entry.py",
    "tests/test_public_repository_rules.py",
    "tests/test_auto_merge_workflow.py",
    "tests/test_qa_workflow_identity.py",
    "tests/test_remove_card_directory.py",
    "tests/test_settings_body_scroll_height.py",
    "tests/test_close_glyph_measurement.py",
    "tests/test_qa_full_scan_completion_cleanup.py",
    "tests/test_qa_settings_cleanup.py",
    "tests/test_similarity_qa_shutdown.py",
    "tests/test_similarity_qa_batch_start.py",
    "tests/test_public_manual_packaging.py",
    "tests/test_export_public_repository.py",
    "tests/test_public_repo_manifest.py",
    "tests/test_public_ci_opensrc.py",
    "tests/test_release_compliance_contract.py",
    "tests/test_third_party_sbom.py",
    "tests/test_localization_ledger.py",
    "tests/test_localization_purity.py",
    "tests/test_repository_update_migration.py",
    "tests/test_build_update_manifest.py",
    "tests/test_hub_install_manifest.py",
    "tests/test_update_product_composition.py",
    "tests/test_sidebar_metadata_picker_contract.py",
    "tests/test_external_ai_playlist_refresh.py",
    "tests/test_release_history_website_contract.py",
    "tests/test_update_legacy_asset_layout.py",
    "tests/test_imgui_wide_codepoint_contract.py",
    "tests/test_macos_focus_ring.py",
    "tests/test_macos_preset_mode.py",
    "tests/test_macos_plugin_host.py",
    "tests/test_main_cpp_split_guards.py",
    "tests/test_behavior_regression_suite.py",
)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="harken-public-checks-") as test_root:
        commands = (
            [sys.executable, "tools/check_release_compliance.py"],
            [sys.executable, "-m", "pytest", *TESTS, "-q", "--basetemp", str(Path(test_root) / "pytest")],
            # Run only the reviewed offline entry points. Keep their timings visible in CI.
            [sys.executable, "-m", "pytest", "-q", "-s",
             "tests/test_legacy_qa.py", "tests/test_qa_cover_wall_stability.py",
             "tests/test_info_family_theme_audit.py", "tests/test_transport_theme_audit.py",
             "--basetemp", str(Path(test_root) / "legacy-qa")],
        )
        for command in commands:
            print("+ " + " ".join(command), flush=True)
            result = subprocess.run(command, cwd=ROOT, check=False)
            if result.returncode:
                return result.returncode
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
