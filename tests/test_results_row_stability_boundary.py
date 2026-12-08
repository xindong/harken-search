from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
HEAT = (ROOT / "src/ui/AuditionHeat.h").read_text(encoding="utf-8")
METRICS = (ROOT / "src/ui/ResultsRowMetrics.h").read_text(encoding="utf-8")
CMAKE = (ROOT / "cmake/harken_search_behavior_tests.cmake").read_text(encoding="utf-8")


def _results_table_block() -> str:
    start = MAIN.index("// File table with sortable columns")
    end = MAIN.index("// F-034 Relink", start)
    return MAIN[start:end]


def test_row_stability_targets_are_wired() -> None:
    assert "TestResultsRowStability" in CMAKE
    assert "TestResultsRowStabilityBoundary" in CMAKE


def test_row_pitch_comes_from_one_helper() -> None:
    # The clipper pitch, the TableNextRow minimum and every cell height must
    # share one computation; recomputing the pitch inline is how the drawn rows
    # and the clipper drifted apart.
    surface = _results_table_block()
    assert "harken::results::ComputeRowMetrics(" in surface
    assert "const float targetRowHeight = rowMetrics.targetRowHeight;" in surface
    assert "const float listCellPadY = rowMetrics.cellPaddingY;" in surface
    assert "const float fixedRowHeight = rowMetrics.rowContentHeight;" in surface
    assert "const float actualRowHeight = rowMetrics.rowHeight;" in surface
    assert "floorf((targetRowHeight - listFontPx) * 0.5f)" not in MAIN


def test_heat_cell_never_claims_the_whole_row() -> None:
    surface = _results_table_block()
    compact = " ".join(surface.split())
    # The cell box comes from the shared helper and is passed the row pitch the
    # clipper was given, not the row's current bounds (which include padding).
    assert "const float heatCellHeight = harken::results::AuditionHeatCellHeight( actualRowHeight, listCellPadY);" in compact
    assert "const float heatCellHeight = (std::max)( resultsTable->RowPosY2" not in compact
    # The row bounds may still centre the dot; they must not size the cell.
    assert "(resultsTable->RowPosY2 - resultsTable->RowPosY1) * 0.5f" in compact
    heat = " ".join(HEAT.split())
    assert "AuditionHeatCellHeight(float rowMinHeight, float rowCellPaddingY) noexcept" in heat
    assert "rowMinHeight, 0.0f) - (std::max)(rowCellPaddingY, 0.0f) * 2.0f" in heat


def test_row_metrics_keep_the_content_box_inside_the_pitch() -> None:
    compact = " ".join(METRICS.split())
    assert "rowHeight - padding * 2.0f" in compact
    assert "std::floor(target)" in compact
