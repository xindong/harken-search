"""Contract: destructive maintenance actions live in the maintenance surfaces and
ask before they run (TASK-20261127-DBF8AD).

Source-level only. The real-window interaction is covered separately by
tools/qa_destructive_maintenance_confirm.py, which needs an interactive desktop.
"""
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / "src"


def read(name):
    return (SRC / name).read_text(encoding="utf-8")


def file_menu_block():
    text = read("main.cpp")
    start = text.index("const bool fileMenuOpen = ImGui::BeginMenu(L(Menu_File));")
    end = text.index("menuChromeFile.reset();", start)
    return text[start:end]


def test_file_menu_keeps_both_rebuilds_but_drops_the_destructive_cleanup():
    block = file_menu_block()
    # 2026-11-28 用户口径：两个波形重建入口留在文件菜单原位。
    assert "Misc_RebuildCurrentWave" in block
    assert "Main_MenuFillMissingWave" in block, "incremental fill must stay in the File menu"
    assert "Main_MenuRebuildAllWave" in block, "full rebuild must stay in the File menu"
    # 清理全库缺失是不可撤销的批量删除，只保留素材库管理器一个入口。
    assert "Misc_CleanGlobalMissing" not in block


def test_incremental_fill_has_no_prompt_and_full_rebuild_asks_first():
    block = file_menu_block()
    fill = block[block.index("Main_MenuFillMissingWave"):block.index("Main_MenuRebuildAllWave")]
    assert "StartIncrementalWaveformRebuild(state)" in fill
    assert "showWaveformRebuildConfirm" not in fill, "incremental fill stays one click"

    rebuild = block[block.index("Main_MenuRebuildAllWave"):]
    rebuild = rebuild[: rebuild.index("ImGui::EndDisabled();")]
    _, skip_confirmation = rebuild.split("if (state.settings.suppressConfirmDialogs) {", 1)
    skip_confirmation, prompt = skip_confirmation.split("} else {", 1)
    prompt = prompt.split("}", 1)[0]
    assert prompt.strip() == "state.showWaveformRebuildConfirm = true;", (
        "the File menu must only request the confirmation dialog"
    )
    for action in ("state.audioEngine.stop();", "StartFullWaveformRebuild(state);"):
        assert action in skip_confirmation and rebuild.count(action) == 1, (
            f"the File menu may call {action} only when confirmation is disabled"
        )

    # The dialog is rendered at top level and starts the rebuild only on confirm.
    body = read("main.cpp")
    dialog = body[body.index("if (state.showWaveformRebuildConfirm)"):]
    dialog = dialog[: dialog.index("aura::ui::EndAlertDialog();", dialog.index("Main_RebuildWaveCacheConfirm"))]
    assert "Main_RebuildWaveCacheConfirmDetail" in dialog


def test_full_waveform_rebuild_only_starts_on_confirm():
    body = read("main.cpp")
    start = body.index("if (state.showWaveformRebuildConfirm)")
    end = body.index("aura::ui::EndAlertDialog();", start)
    dialog = body[start:end]

    before_buttons, buttons = dialog.split("if (aura::ui::ActionButton(L(Main_ConfirmBtn),", 1)
    confirm, cancel = buttons.split("if (aura::ui::ActionButton(L(Cancel),", 1)
    confirm_body = confirm.split("{", 1)[1].split("}", 1)[0]
    cancel_body = cancel.split("{", 1)[1].split("}", 1)[0]
    assert dialog.count("StartFullWaveformRebuild(state);") == 1
    assert "StartFullWaveformRebuild(state);" in confirm_body
    assert dialog.count("state.audioEngine.stop();") == 1
    assert "state.audioEngine.stop();" in confirm_body
    assert "ImGui::OpenPopup(L(Main_RebuildWaveCacheConfirm));" in before_buttons
    assert cancel_body.strip() == "ImGui::CloseCurrentPopup();"


def test_library_manager_cleanup_is_confirmed_and_shows_the_count():
    text = read("main.cpp")
    click_start = text.index("const bool canPurgeMissingSelection")
    click_block = text[click_start:text.index("ImGui::Spacing();", click_start)]
    assert "BeginCleanMissingCountProbe(state);" in click_block
    assert "showCleanMissingConfirmDialog = true;" in click_block
    assert "suppressConfirmDialogs" in click_block, "the skip-confirmations switch must still work"

    dialog_start = text.index("if (state.showCleanMissingConfirmDialog)")
    dialog = text[dialog_start:text.index("aura::ui::EndAlertDialog();", dialog_start)]
    assert "Misc_CleanGlobalMissingConfirmFmt" in dialog, "the dialog must show the affected row count"
    assert "Main_ConfirmBtn" in dialog and "L(Cancel)" in dialog
    assert "StartGlobalMissingRecordsCleanup(state);" in dialog
    assert "StopCleanMissingCountProbe(state);" in dialog, "the count thread must be joined on close"

    start = text.index("void StopCleanMissingCountProbe(AppState& state) {")
    probe = text[start:start + 1400]
    assert "countMissingFilesOnDisk(" in probe
    assert ".join()" in probe, "the count thread must be joinable"
    assert ".detach()" not in probe


def test_settings_maintenance_does_not_duplicate_the_rebuilds():
    page = read("SettingsMaintenanceTools.inl")
    assert "Main_MenuFillMissingWave" not in page
    assert "Main_MenuRebuildAllWave" not in page


def test_new_copy_exists_in_every_language():
    import json

    ledger = json.loads((Path(__file__).resolve().parents[1] / "locale" /
                         "harken.ui.strings.json").read_text(encoding="utf-8"))
    entries = {item["id"]: item for item in ledger["entries"]}
    for key in ("Misc_CleanGlobalMissingConfirmTitle", "Misc_CleanGlobalMissingConfirmFmt",
                "Misc_CleanGlobalMissingCounting", "Main_RebuildWaveCacheConfirm",
                "Main_RebuildWaveCacheConfirmDetail"):
        entry = entries[key]
        for language in ("zh", "en", "ja"):
            assert entry.get(language), f"{key} is missing {language}"


def main():
    failures = 0
    tests = [value for name, value in sorted(globals().items())
             if name.startswith("test_") and callable(value)]
    for test in tests:
        try:
            test()
        except AssertionError as error:
            failures += 1
            print(f"FAIL {test.__name__}: {error}")
        else:
            print(f"PASS {test.__name__}")
    print(f"{len(tests) - failures}/{len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
