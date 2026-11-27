from pathlib import Path

import json


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
APPSTATE = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
REPAIR = (ROOT / "src/AsyncSearchCountFacetRepairSubmission.cpp").read_text(encoding="utf-8")
LEDGER = json.loads((ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8"))
CMAKE = (ROOT / "cmake/harken_search_behavior_tests.cmake").read_text(encoding="utf-8")


def _overlay_block() -> str:
    start = MAIN.index("auto DrawResultsFeedbackOverlay")
    end = MAIN.index("// File table with sortable columns", start)
    return MAIN[start:end]


def _entry(key: str) -> dict:
    for item in LEDGER["entries"]:
        if item["id"] == key:
            return item
    raise AssertionError(f"missing locale entry: {key}")


def test_locale_copy_matches_the_approved_wording() -> None:
    assert _entry("Results_EmptyNoMatchFmt")["zh"] == "没有匹配「%s」的素材"
    assert _entry("Results_EmptyFiltersActiveFmt")["zh"] == "当前还有 %d 个筛选条件在生效"
    assert _entry("Results_EmptySearchWholeLibrary")["zh"] == "在整个库中搜索"
    assert _entry("Results_SearchingFmt")["zh"] == "正在搜索… 已用 %.1f 秒"
    assert all(item["id"] != "Results_EmptyClearFilters" for item in LEDGER["entries"])
    assert _entry("Main_ClearAllBtn2")["zh"] == "清除全部"


def test_search_start_timestamp_covers_both_submit_paths() -> None:
    assert APPSTATE.count("lastSearchStartedAt") >= 1
    stamp = "state.lastSearchStartedAt = std::chrono::steady_clock::now();"
    assert MAIN.count(stamp) == 1
    assert REPAIR.count(stamp) == 1


def test_empty_state_is_inline_and_never_reserves_layout() -> None:
    block = _overlay_block()
    assert "constexpr double kSearchFeedbackDelaySeconds = 0.4;" in block
    assert "state.viewMode == ViewMode::Database" in block
    assert "state.asyncSearchInProgress" in block
    assert "state.searchResults.empty()" in block
    assert "state.searchBuffer[0] != '\\0'" in block
    assert "state.filterQueryState != FilterQueryState::Debouncing" in block
    assert "state.filterQueryState != FilterQueryState::Error" in block
    assert "state.database.getFileCount() <= 0" in block
    assert "TableNextRow" not in block
    assert "SetScrollY" not in block
    for forbidden in (
        '"##EmptyResultsSurface"',
        "showStandaloneEmptyResultsSurface",
        "kStandaloneEmptyResultsSurfaceHeight",
    ):
        assert forbidden not in MAIN


def test_two_actions_reuse_the_existing_filter_and_search_paths() -> None:
    block = _overlay_block()
    assert 'L(Main_ClearAllBtn2)' in block
    assert "ClearAllFiltersForShowAll(state);" in block
    assert "RefreshSearchResults(state, true);" in block
    assert 'L(Results_EmptySearchWholeLibrary)' in block
    assert "state.searchBuffer[0] = '\\0';" in block
    assert "state.focusSearchBar = true;" in block
    assert "state.searchDebounce.reset();" in block
    assert "AutoRenameTabBySearch(state, \"\");" in block
    assert block.count("aura::ui::ActionButton(") == 2


def test_feedback_is_drawn_above_the_table_but_not_above_other_windows() -> None:
    block = _overlay_block()
    assert "BringWindowToDisplayFront" in block
    assert block.count("bringFeedbackToFront();") == 2
    assert "GetTopMostPopupModal" in block
    assert "ImGuiPopupFlags_AnyPopupId" in block
    assert "ImGuiWindowFlags_NoInputs" in block


def test_contract_is_registered() -> None:
    assert "TestResultsSearchFeedbackContract" in CMAKE
    assert "test_results_search_feedback_contract.py" in CMAKE


if __name__ == "__main__":
    test_locale_copy_matches_the_approved_wording()
    test_search_start_timestamp_covers_both_submit_paths()
    test_empty_state_is_inline_and_never_reserves_layout()
    test_two_actions_reuse_the_existing_filter_and_search_paths()
    test_feedback_is_drawn_above_the_table_but_not_above_other_windows()
    test_contract_is_registered()
    print("PASS")
