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
    return text[start:text.index("// Database management submenu", start)]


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
    assert "showWaveformRebuildConfirm = true;" in rebuild
    assert "suppressConfirmDialogs" in rebuild
    assert "StartFullWaveformRebuild(state)" in rebuild

    # The dialog is rendered at top level and starts the rebuild only on confirm.
    body = read("main.cpp")
    dialog = body[body.index("if (state.showWaveformRebuildConfirm)"):]
    dialog = dialog[: dialog.index("aura::ui::EndAlertDialog();", dialog.index("Main_RebuildWaveCacheConfirm"))]
    assert "Main_RebuildWaveCacheConfirmDetail" in dialog
    assert "Main_ConfirmBtn" in dialog and "L(Cancel)" in dialog
    assert "StartFullWaveformRebuild(state)" in dialog


def test_library_manager_cleanup_is_confirmed_and_shows_the_count():
    text = read("main.cpp")
    manager = text[text.index("const bool canPurgeMissingSelection"):]
    manager = manager[: manager.index("ImGui::EndDisabled();", manager.index("Main_CleanMissingRecords"))]
    assert "BeginCleanMissingCountProbe(state);" in manager
    assert "showCleanMissingConfirmDialog = true;" in manager
    assert "StartGlobalMissingRecordsCleanup(state);" in manager
    # Suppressing confirmations keeps the old one-click behaviour.
    assert "suppressConfirmDialogs" in manager

    start = text.index("static void BeginCleanMissingCountProbe")
    probe = text[start:start + 900]
    assert "countMissingFilesOnDisk()" in probe
    assert ".detach()" in probe, "the count must not run on the UI thread"

    dialog = text.index("Misc_CleanGlobalMissingConfirmTitle")
    body = text[dialog:dialog + 1600]
    assert "Misc_CleanGlobalMissingConfirmFmt" in body, "the dialog must show the affected row count"
    assert "Main_ConfirmBtn" in body and "L(Cancel)" in body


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
