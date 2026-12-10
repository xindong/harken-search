from pathlib import Path

import json
import re


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
APPSTATE = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
REPAIR = (ROOT / "src/AsyncSearchCountFacetRepairSubmission.cpp").read_text(encoding="utf-8")
WINDOWS_MAIN = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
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
    assert _entry("Results_EmptyFiltersActiveFmt")["zh"] == "%d 个筛选生效"
    assert _entry("Results_SearchingFmt")["zh"] == "正在搜索… 已用 %.1f 秒"
    assert _entry("Main_ClearAllBtn2")["zh"] == "清除全部"
    assert all(item["id"] != "Results_EmptyClearFilters" for item in LEDGER["entries"])


def test_search_start_timestamp_covers_both_submit_paths() -> None:
    assert APPSTATE.count("lastSearchStartedAt") >= 1
    stamp = "state.lastSearchStartedAt = std::chrono::steady_clock::now();"
    assert MAIN.count(stamp) == 1
    assert REPAIR.count(stamp) == 1


def test_empty_state_is_one_line_in_the_list_reading_flow() -> None:
    block = _overlay_block()
    assert "constexpr double kSearchFeedbackDelaySeconds = 0.4;" in block
    assert "state.viewMode == ViewMode::Database" in block
    assert "state.asyncSearchInProgress" in block
    assert "state.searchResults.empty()" in block
    assert "state.searchBuffer[0] != '\\0'" in block
    assert "state.filterQueryState != FilterQueryState::Debouncing" in block
    assert "state.filterQueryState != FilterQueryState::Error" in block
    assert "s_feedbackLibraryCount <= 0" in block
    assert "now - s_feedbackLibraryCountCheckedAt >= 2.0" in block

    # Reading-flow placement: list font, first-column inset, 24-30 px below
    # the header, no vertical centering and no emphasis face.
    assert "GetUIListEmphasis" not in block
    assert "GetUIListFont" in block
    assert "workspacePx(18.0f)" in block
    assert "workspacePx(26.0f)" in block
    assert "(bodySize.y - contentHeight) * 0.5f" not in block
    assert "std::vector<std::string> lines" in block
    assert "wrapWidth" in block
    assert "if (unit == \" \") {" in block
    assert block.count("i += unitLength;") >= 2
    assert "drawList->AddText" in block

    # Empty-state surface is now purely informational.
    assert "Main_ClearAllBtn2" not in block
    assert "ClearAllFiltersForShowAll" not in block
    assert "ClearAllFiltersLink" not in block
    assert "InvisibleButton" not in block
    assert "SetMouseCursor(ImGuiMouseCursor_Hand)" not in block
    assert "ImGui::GetWindowDrawList()" in block
    assert "ImGui::Begin(" not in block
    assert "BeginTransientScrollbarWindow" not in block
    assert "BringWindowToDisplayFront" not in block

    # Same inline constraints as before.
    assert "TableNextRow" not in block
    assert "SetScrollY" not in block
    for forbidden in (
        '"##EmptyResultsSurface"',
        "showStandaloneEmptyResultsSurface",
        "kStandaloneEmptyResultsSurfaceHeight",
    ):
        assert forbidden not in MAIN


def test_filter_bar_keeps_the_only_clear_entry() -> None:
    block = _overlay_block()
    assert "resultsFeedbackEmptyClearAll" not in APPSTATE
    assert "resultsFeedbackClearHovered" not in APPSTATE
    assert "resultsFeedbackWindowHovered" not in APPSTATE
    assert "results_feedback_pointer" not in WINDOWS_MAIN
    assert "filter_clear_pointer" in WINDOWS_MAIN
    assert 'state.qaFilterUiRects.find("clear_all")' in WINDOWS_MAIN

    # The existing filter bar remains the one clear entry.
    filter_bar = MAIN[MAIN.index("// Display filter bar if any filters are active"):
                      MAIN.index("// File table with sortable columns")]
    clear_button = re.search(
        r"if \(ImGui::Button\(L\(Main_ClearAllBtn2\)\)\) \{([^{}]*)\}",
        filter_bar,
    )
    assert clear_button, "The filter bar must expose a Clear All button"
    action = clear_button.group(1)
    reset = "ClearAllFiltersForShowAll(state);"
    refresh = "RefreshSearchResults(state, true);"
    persist = "state.syncToTab();"
    assert all(step in action for step in (reset, refresh, persist))
    assert action.index(reset) < action.index(refresh) < action.index(persist)


def test_clear_all_resets_text_path_and_cover_filters() -> None:
    start = MAIN.index("static void ClearAllFiltersForShowAll(AppState& state, bool explicitRefresh) {")
    end = MAIN.index("void LoadAllFilesFiltered(", start)
    reset = MAIN[start:end]
    for statement in (
        "state.searchBuffer[0] = '\\0';",
        "state.uiState.pendingFolderPath.clear();",
        "state.folderFilterActive = false;",
        "state.selectedFolderPath.clear();",
        "state.coverFilterActive = false;",
        "state.coverFilterPath.clear();",
        "state.coverFilterMatchSig = 0;",
        "state.coverFilterMatchPaths.clear();",
        "state.coverFilterIndex = 0;",
    ):
        assert statement in reset, f"Clear All no longer resets {statement}"


def test_empty_state_counts_structural_filters_not_search_terms() -> None:
    assert re.search(
        r"switch \(filter\.type\) \{\s*"
        r"case FilterChipType::Keyword:\s*"
        r"case FilterChipType::ExcludeKeyword:\s*"
        r"case FilterChipType::FieldKeyword:\s*"
        r"case FilterChipType::ExcludeField:\s*break;\s*"
        r"default:\s*\+\+activeResultFilterCount;",
        MAIN,
    )
    block = _overlay_block()
    assert re.search(
        r"if \(activeResultFilterCount > 0\) \{\s*"
        r"snprintf\(filterLine, sizeof\(filterLine\), L\(Results_EmptyFiltersActiveFmt\),"
        r"\s*activeResultFilterCount\);",
        block,
    )
    assert re.search(
        r"if \(filterLine\[0\]\) \{\s*message \+= separator;\s*message \+= filterLine;",
        block,
    )


def test_feedback_is_drawn_into_the_results_table() -> None:
    block = _overlay_block()
    assert "ImGui::GetWindowDrawList()" in block
    assert "drawList->AddText" in block
    assert "ImGui::Begin(" not in block
    assert "BeginTransientScrollbarWindow" not in block
    assert "BringWindowToDisplayFront" not in block
    assert "ImGui::Dummy(" not in block


def test_mac_searching_feedback_wraps_in_the_results_reading_flow() -> None:
    block = _overlay_block()
    searching = block[block.index("if (searching) {"):block.index("if (!noResults) return;")]
    assert "#if defined(__APPLE__)" in searching
    mac = searching[searching.index("#if defined(__APPLE__)"):searching.index("#else")]
    assert "bodyPos.x + workspacePx(18.0f)" in mac
    assert "bodyPos.y + workspacePx(26.0f)" in mac
    assert "bodyRect.Max.x - textPos.x" in mac
    assert "results.secondaryText" in mac
    assert "ImGui::CalcTextSize(status, nullptr, false, wrapWidth)" in mac
    assert "status, nullptr, wrapWidth, &clipRect" in mac
    assert "AddRect" not in mac


def test_mac_enter_requery_preserves_visible_database_rows() -> None:
    start = MAIN.index("if (!rejectInvalidSlashSearch(textToSearch))")
    end = MAIN.index('DIAG_ACTION("Search", "Immediate Commit via Enter")', start)
    commit = MAIN[start:end]
    assert "#if defined(__APPLE__)" in commit
    before_mac, mac_and_tail = commit.split("#if defined(__APPLE__)", 1)
    mac, tail = mac_and_tail.split("#endif", 1)
    assert "state.viewMode == ViewMode::Database" in mac
    assert "textToSearch == state.lastAppliedSearchText" in mac
    assert "state.lastAppliedSearchText = textToSearch" not in before_mac
    assert "!state.searchResults.empty()" in mac
    assert "state.loadedCount > AppState::PAGE_SIZE" in mac
    assert "RefreshSearchResultsWithRowLimit(state, false, resultLimit)" in mac
    assert "RefreshSearchResults(state, true)" in tail
    refresh = MAIN[MAIN.index("static uint64_t RefreshSearchResultsWithRowLimit("):]
    assert "resultLimit, 0, true, needFacets" in refresh[:refresh.index("void RefreshSearchResults(")]


def test_syntax_error_has_distinct_feedback_and_no_result_count() -> None:
    assert _entry("Results_SearchSyntaxError")["zh"] == "搜索语法有误，请检查引号、括号和运算符。"
    assert 'ImGui::TextWrapped("%s", L(Results_SearchSyntaxError))' in MAIN
    assert "if (showSearchSyntaxError) return std::string();" in MAIN


def test_contract_is_registered() -> None:
    assert "TestResultsSearchFeedbackContract" in CMAKE
    assert "test_results_search_feedback_contract.py" in CMAKE


if __name__ == "__main__":
    test_locale_copy_matches_the_approved_wording()
    test_search_start_timestamp_covers_both_submit_paths()
    test_empty_state_is_one_line_in_the_list_reading_flow()
    test_filter_bar_keeps_the_only_clear_entry()
    test_empty_state_counts_structural_filters_not_search_terms()
    test_clear_all_resets_text_path_and_cover_filters()
    test_feedback_is_drawn_into_the_results_table()
    test_mac_searching_feedback_wraps_in_the_results_reading_flow()
    test_mac_enter_requery_preserves_visible_database_rows()
    test_syntax_error_has_distinct_feedback_and_no_result_count()
    test_contract_is_registered()
    print("PASS")
