// Results-list row stability: the pitch handed to the list clipper must be the
// pitch the table actually draws. A cell that is as tall as the whole row grows
// the row past that pitch, and the list then slides against the scrollbar a
// little more on every scroll step.
#include "ui/AuditionHeat.h"
#include "ui/ResultsPanelLayout.h"
#include "ui/ResultsRowMetrics.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++g_failures;
}

bool Near(float left, float right, float epsilon = 0.01f) {
    return std::fabs(left - right) <= epsilon;
}

struct DrawnRow {
    int index = -1;
    float y1 = 0.0f;
};

// One rendered frame of the results list. The same fixture renders the healthy
// layout and the historical "heat cell is as tall as the whole row" layout, so
// the stability assertions are proven to react to that difference.
struct TableProbe {
    float rowHeight = 0.0f;
    float cellPaddingY = 0.0f;
    float rowContentHeight = 0.0f;
    bool fullRowHeatCell = false;
    int rowCount = 0;
    std::vector<DrawnRow> drawn;
    float scrollY = 0.0f;
    float scrollMaxY = 0.0f;
    int fullVisibleRows = 0;
    float viewportHeight = 0.0f;
    int selected = -1;
    bool scrollToSelected = false;
    bool selectedFullyVisible = false;
};

void RenderFrame(const char* tableName, TableProbe& probe, float requestedScrollY) {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("RowStabilityHost", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4.0f, probe.cellPaddingY));
    // The file table has a horizontal scrollbar as well as a frozen header.
    // Both affect the last row's clip boundary and maximum scroll offset.
    const bool fileTable = probe.selected >= 0;
    const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | harken::results::TableOuterFlags(false) |
        (fileTable ? ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingStretchProp
                   : ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit);
    if (ImGui::BeginTable(tableName, 4, flags, ImVec2(0.0f, 0.0f), fileTable ? 1700.0f : 0.0f)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Wave", ImGuiTableColumnFlags_WidthFixed, 200.0f);
        ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Heat", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        ImGuiTable* table = ImGui::GetCurrentTable();
        // After the frozen header has been drawn, its lower edge bounds the body.
        const float bodyTop = (std::max)(table->InnerClipRect.Min.y, table->RowPosY2);
        const float bodyBottom = table->InnerClipRect.Max.y;
        probe.viewportHeight = bodyBottom - bodyTop;
        probe.fullVisibleRows = 0;
        probe.selectedFullyVisible = false;
        if (probe.selected < 0) {
            ImGui::SetScrollY(requestedScrollY);
        } else if (probe.scrollToSelected) {
            probe.scrollToSelected = harken::results::ScrollToSelectedRow(
                probe.selected, probe.rowHeight, probe.viewportHeight, true);
        }
        probe.scrollMaxY = ImGui::GetScrollMaxY();
        probe.scrollY = ImGui::GetScrollY();
        probe.drawn.clear();

        const float heatCell = probe.fullRowHeatCell
            ? probe.rowHeight
            : harken::results::AuditionHeatCellHeight(probe.rowHeight, probe.cellPaddingY);
        ImGuiListClipper clipper;
        clipper.Begin(probe.rowCount, probe.rowHeight);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                ImGui::TableNextRow(0, probe.rowHeight);
                const float rowTop = table->RowPosY1;
                probe.drawn.push_back({i, rowTop});
                if (rowTop >= bodyTop && rowTop + probe.rowHeight <= bodyBottom) {
                    ++probe.fullVisibleRows;
                    if (i == probe.selected) probe.selectedFullyVisible = true;
                }
                ImGui::TableNextColumn();
                ImGui::PushID(i);
                ImGui::Selectable("##RowSelect", i == probe.selected,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                  ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0.0f, probe.rowContentHeight));
                ImGui::PopID();
                if (i == probe.selected && probe.scrollToSelected) {
                    ImGui::SetScrollHereY(0.5f);
                    probe.scrollToSelected = false;
                }
                ImGui::TableNextColumn();
                ImGui::Dummy(ImVec2(200.0f, probe.rowContentHeight));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted("00:00:01.15");
                ImGui::TableNextColumn();
                ImGui::Dummy(ImVec2(60.0f, heatCell));
            }
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    ImGui::End();
    ImGui::Render();
}

// Pitch between two adjacent rows in the same frame; -1 when the frame drew
// fewer than two consecutive rows.
float MeasuredPitch(const TableProbe& probe) {
    for (size_t i = 1; i < probe.drawn.size(); ++i) {
        if (probe.drawn[i].index == probe.drawn[i - 1].index + 1)
            return probe.drawn[i].y1 - probe.drawn[i - 1].y1;
    }
    return -1.0f;
}

float WorstPitchError(const TableProbe& probe) {
    float worst = 0.0f;
    for (size_t i = 1; i < probe.drawn.size(); ++i) {
        if (probe.drawn[i].index != probe.drawn[i - 1].index + 1) continue;
        const float pitch = probe.drawn[i].y1 - probe.drawn[i - 1].y1;
        worst = (std::max)(worst, std::fabs(pitch - probe.rowHeight));
    }
    return worst;
}

void TestRowMetricsKeepEveryCellInsideTheRow() {
    using namespace harken::results;
    const float rowHeights[] = {16.0f, 20.0f, 24.0f, 28.0f, 32.0f, 40.0f, 48.0f, 60.0f};
    const float fontSizes[] = {11.0f, 13.0f, 18.0f, 20.0f, 26.0f};
    const float scales[] = {0.5f, 0.8f, 0.9f, 1.0f, 1.25f, 1.5f, 2.0f};
    int cases = 0;
    for (float configured : rowHeights) {
        for (float font : fontSizes) {
            for (float scale : scales) {
                const RowMetrics metrics = ComputeRowMetrics(configured, font, font, scale);
                ++cases;
                Check(Near(metrics.rowHeight, std::floor(metrics.targetRowHeight)),
                      "row pitch is the whole-pixel target so scroll and rows agree");
                Check(Near(metrics.rowContentHeight + metrics.cellPaddingY * 2.0f, metrics.rowHeight),
                      "row content plus the table's own cell padding is exactly the row pitch");
                Check(metrics.rowContentHeight + 0.01f >= font,
                      "the list font fits inside the row content box");
                Check(Near(AuditionHeatCellHeight(metrics.rowHeight, metrics.cellPaddingY),
                           metrics.rowContentHeight),
                      "the heat cell fills the row content box, never the row plus padding");
                Check(AuditionHeatCellHeight(metrics.rowHeight, metrics.cellPaddingY) +
                          metrics.cellPaddingY * 2.0f <= metrics.rowHeight + 0.01f,
                      "no cell may grow the row past the clipper pitch");
            }
        }
    }
    Check(cases == 8 * 5 * 7, "the whole metrics matrix was exercised");
    Check(Near(AuditionHeatCellHeight(0.0f, 2.0f), 0.0f), "an empty row never yields a negative cell");
    Check(Near(AuditionHeatCellHeight(28.0f, -1.0f), 28.0f), "a negative padding cannot inflate the cell");
}

void TestSpaceForOneDockedResult() {
    using namespace harken::results;
    // Measured with three files and both side panels open. "shared" excludes
    // the menu, toolbar, quick bar, splitter and other fixed bands.
    struct Case {
        float scale, shared, oldLimit, headerBottom, scrollbar, expectedWave;
    };
    const Case cases[] = {
        {1.00f, 657, 457, 103,   12, 200},
        {1.25f, 630, 430, 125.5f,15, 250},
        {1.50f, 603, 403, 150,   18, 300},
        {1.75f, 576, 376, 172.5f,21, 323},
        {2.00f, 547, 347, 201,   24, 256},
    };
    for (const auto& c : cases) {
        const float pitch = ComputeRowMetrics(28, 18 * c.scale, 18 * c.scale, c.scale).rowHeight;
        const float need = HeightForFirstRow(c.headerBottom, pitch, c.scrollbar, 4, 2);
        const float limit = LimitWaveformForRow(c.oldLimit, 96 * c.scale, c.shared, need);
        const float wave = (std::min)(200 * c.scale, limit);
        const float body = c.shared - wave - 8 - c.headerBottom - c.scrollbar;
        Check(body >= pitch, "a complete file row fits under the header and above the scrollbar");
        Check(Near(wave, c.expectedWave), "only take the missing space from the docked waveform");
        Check(limit <= c.oldLimit && limit >= 96 * c.scale, "splitter bounds stay ordered");
    }
    Check(Near(LimitWaveformForRow(347, 192, 547, 0), 347), "no table keeps the old limit");
    Check(Near(LimitWaveformForRow(300, 192, 420, 291), 192), "never shrink below the waveform minimum");
    Check(!CanFitDockedWaveform(444, 192, 291), "a 657-point window at 200% still needs the short layout");
    Check(!CanFitDockedWaveform(482, 192, 291), "one point short of fitting both");
    Check(CanFitDockedWaveform(483, 192, 291), "restore the dock exactly when both fit");
    Check(CanFitDockedWaveform(403, 144, 220), "keep the existing 150% minimum-window layout");
    Check(CanFitDockedWaveform(140, 192, 0), "no measured file row keeps the existing visibility rule");
    Check(Near(HeightForFirstRow(201, 80, 0, 4, 2), 291), "custom pitch and no scrollbar");
    // Windows at 125% system and 200% interface scale: row 70, header 55, scrollbar 30.
    const float actual = HeightForFirstRow(248, 70, 30, 4, 2);
    const float estimate = HeightForFirstRow(193 + 70, 70, 30, 4, 2);
    Check(Near(actual, 358), "125% x 200% needs header, row and scrollbar");
    Check(estimate >= actual && estimate - actual < 70, "a table that was never drawn asks for enough room");
    Check(!NeedsTightSpacing(358, 358), "keep normal gaps when the row fits exactly");
    Check(NeedsTightSpacing(357, 358), "close the gaps one point short");
    Check(!NeedsTightSpacing(100, 0), "no measured file row keeps normal gaps");
}

// Windows at 125% system and 200% interface scale, default window. The table
// first starts below the panel's clip edge, so ImGui never opens it. Run the
// same budget as the workspace for several frames and watch the row come back.
void TestRowRecoversFromAFullyClippedTable() {
    using namespace harken::results;
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(900.0f, 700.0f);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = style.ItemSpacing = style.CellPadding = ImVec2(0.0f, 0.0f);
    style.WindowBorderSize = style.ChildBorderSize = 0.0f;
    style.ScrollbarSize = 30.0f;
    constexpr float shared = 591.0f, waveFloor = 240.0f, baseHeight = 200.0f;
    constexpr float row = 70.0f, header = 55.0f, tableTop = 193.0f, saving = 35.0f;
    float stored = 0.0f;
    float settled = 0.0f;
    for (int frame = 0; frame < 8; ++frame) {
        const bool fits = CanFitDockedWaveform(shared, waveFloor, stored > 0.0f ? (std::max)(stored, baseHeight) : 0.0f);
        const bool tight = !fits;
        Check(fits || CanFitDockedWaveform(shared, waveFloor, stored - saving), "the waveform stays docked");
        const float required = tight ? stored - saving : stored;
        const float wave = LimitWaveformForRow(shared - (std::max)(required, baseHeight), waveFloor, shared, required);
        const float saved = tight ? saving : 0.0f;
        bool drawn = false;
        float body = 0.0f;
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("Recovery", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
        ImGui::BeginChild("Panel", ImVec2(800.0f, shared - wave - 8.0f), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const float panelTop = ImGui::GetWindowPos().y;
        ImGui::Dummy(ImVec2(1.0f, tableTop - saved));
        float measured = saved + HeightForFirstRow(
            ImGui::GetCursorScreenPos().y - panelTop + row, row, style.ScrollbarSize, 4.0f, 2.0f);
        if (ImGui::BeginTable("Files", 2, ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_BordersOuter, ImVec2(0.0f, 0.0f), 1700.0f)) {
            drawn = true;
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers, header);
            const ImGuiTable* table = ImGui::GetCurrentTable();
            const float bodyTop = table->RowPosY2;
            measured = saved + HeightForFirstRow(bodyTop - panelTop, row,
                ImGui::GetCurrentWindow()->ScrollbarSizes.y, 4.0f, 2.0f);
            body = table->InnerClipRect.Max.y - bodyTop;
            for (int i = 0; i < 3; ++i) ImGui::TableNextRow(0, row);
            ImGui::EndTable();
        }
        ImGui::EndChild();
        ImGui::End();
        ImGui::Render();
        stored = measured;
        if (frame == 0) Check(!drawn, "the first frame reproduces the table that is never drawn");
        else Check(drawn, "the estimate opens the table on the next frame");
        // ImGui knows a new table's horizontal scrollbar only after its first
        // frame, so the measured height is final from the fourth frame on.
        if (frame >= 3) Check(body >= row, "one complete row stays visible");
        if (frame == 3) settled = stored;
        if (frame > 3) Check(Near(stored, settled), "tightening the gaps does not change the stored height");
    }
    ImGui::DestroyContext();
}

void TestSelectionUnderFrozenHeader(float scale) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(900.0f, 150.0f);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImFontConfig font;
    font.SizePixels = 18.0f;
    io.Fonts->AddFontDefault(&font);
    ImGui::GetStyle().FontSizeBase = font.SizePixels;
    ImGui::GetStyle().FontScaleMain = scale;
    const auto metrics = harken::results::ComputeRowMetrics(28, 18 * scale, 18 * scale, scale);
    TableProbe probe;
    probe.rowCount = 3;
    probe.selected = 0;
    probe.rowHeight = metrics.rowHeight;
    probe.cellPaddingY = metrics.cellPaddingY;
    probe.rowContentHeight = metrics.rowContentHeight;
    auto frame = [&]() { RenderFrame("OneRowSelection", probe, 0.0f); };
    for (int i = 0; i < 4; ++i) frame();
    // Leave only the two spare points measured in the high-scale workspace.
    io.DisplaySize.y += probe.rowHeight + 2.0f - probe.viewportHeight;
    for (int i = 0; i < 4; ++i) frame();
    Check(Near(probe.viewportHeight, probe.rowHeight + 2.0f),
          "frozen header leaves room for just one full row");
    for (int index : {0, 1, 2, 1, 0}) {
        probe.selected = index;
        probe.scrollToSelected = true;
        frame(); // A single key press queues a jump for the next frame.
        Check(!probe.scrollToSelected, "compact navigation leaves no deferred center request");
        for (int i = 0; i < 3; ++i) {
            frame();
            Check(probe.selectedFullyVisible, "selected row stays between the header and body bottom");
        }
    }
    ImGui::DestroyContext();
}

void TestDrawnPitchTracksTheClipperWhileScrolling(bool fullRowHeatCell,
                                                float configuredHeight = 28.0f,
                                                float scale = 1.0f) {
    using namespace harken::results;
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(900.0f, 520.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImFontConfig font;
    font.SizePixels = 18.0f;
    io.Fonts->AddFontDefault(&font);
    ImGui::GetStyle().FontSizeBase = font.SizePixels;
    ImGui::GetStyle().FontScaleMain = scale;
    ImGui::GetStyle().ScrollbarSize = 12.0f;

    const float fontPixels = font.SizePixels * scale;
    const RowMetrics metrics = ComputeRowMetrics(configuredHeight, fontPixels, fontPixels, scale);
    TableProbe probe;
    probe.rowHeight = metrics.rowHeight;
    probe.cellPaddingY = metrics.cellPaddingY;
    probe.rowContentHeight = metrics.rowContentHeight;
    probe.fullRowHeatCell = fullRowHeatCell;
    probe.rowCount = 400;

    const char* tableName = fullRowHeatCell ? "RowStabilityFullRowCell" : "RowStabilityList";
    // Warm up so the table settles its scroll extent and frozen header.
    for (int frame = 0; frame < 4; ++frame) {
        RenderFrame(tableName, probe, 0.0f);
    }

    const float expectedPitch = metrics.rowHeight + (fullRowHeatCell ? metrics.cellPaddingY * 2.0f : 0.0f);
    Check(Near(MeasuredPitch(probe), expectedPitch),
          fullRowHeatCell
              ? "a full-row heat cell grows every row, so the list cannot keep its pitch"
              : "every drawn row is exactly one clipper pitch tall");

    if (fullRowHeatCell) {
        ImGui::DestroyContext();
        return;
    }

    // Scroll in uneven wheel-sized steps and require one tracked row to keep a
    // constant distance to the scroll offset: content must move one-to-one.
    float trackedYPlusScroll = 0.0f;
    int trackedIndex = -1;
    int trackedSamples = 0;
    float worstResidual = 0.0f;
    float worstPitchError = 0.0f;
    int visibleRowShortfalls = 0;
    float requestedScroll = 0.0f;
    for (int frame = 0; frame < 120; ++frame) {
        requestedScroll += 7.0f;
        RenderFrame(tableName, probe, requestedScroll);
        worstPitchError = (std::max)(worstPitchError, WorstPitchError(probe));
        // At most one otherwise complete row can straddle the viewport edges.
        const int minimumRows = static_cast<int>(probe.viewportHeight / metrics.rowHeight) - 1;
        if (probe.fullVisibleRows < minimumRows) ++visibleRowShortfalls;
        const int wantIndex = (int)(probe.scrollY / metrics.rowHeight) + 3;
        for (const DrawnRow& row : probe.drawn) {
            if (row.index != wantIndex) continue;
            const float value = row.y1 + probe.scrollY;
            if (row.index != trackedIndex) {
                trackedIndex = row.index;
                trackedYPlusScroll = value;
                continue;
            }
            worstResidual = (std::max)(worstResidual, std::fabs(value - trackedYPlusScroll));
            ++trackedSamples;
        }
    }
    Check(visibleRowShortfalls == 0, "scrolling keeps the expected full rows on screen");
    Check(trackedSamples > 20, "the scroll sweep kept one row on screen long enough to track it");
    Check(Near(worstPitchError, 0.0f, 0.01f),
          "no frame draws a row taller than the clipper pitch while scrolling");
    Check(Near(worstResidual, 0.0f, 0.01f),
          "a tracked row keeps the same distance to the scrollbar: content never jumps");

    // Async refresh: a new result set arrives while the list is scrolled. The
    // drawn rows must keep the same pitch and stay one-to-one with the (possibly
    // clamped) scroll offset instead of re-anchoring themselves.
    probe.rowCount = 120;
    float refreshWorstPitch = 0.0f;
    float refreshWorstResidual = 0.0f;
    float expectedYPlusScroll = -1.0f;
    int refreshIndex = -1;
    int refreshSamples = 0;
    for (int frame = 0; frame < 40; ++frame) {
        requestedScroll += 11.0f;
        RenderFrame(tableName, probe, requestedScroll);
        refreshWorstPitch = (std::max)(refreshWorstPitch, WorstPitchError(probe));
        const int wantIndex = (int)(probe.scrollY / metrics.rowHeight) + 2;
        for (const DrawnRow& row : probe.drawn) {
            if (row.index != wantIndex) continue;
            const float value = row.y1 + probe.scrollY;
            if (row.index != refreshIndex) {
                refreshIndex = row.index;
                expectedYPlusScroll = value;
                continue;
            }
            refreshWorstResidual = (std::max)(refreshWorstResidual, std::fabs(value - expectedYPlusScroll));
            ++refreshSamples;
        }
    }
    Check(Near(refreshWorstPitch, 0.0f, 0.01f),
          "a refreshed result set keeps drawing exactly one row pitch per row");
    Check(refreshSamples > 5, "the refreshed list kept a row on screen long enough to track it");
    Check(Near(refreshWorstResidual, 0.0f, 0.01f),
          "the refreshed list keeps its rows anchored to the scroll offset");
    // Now shrink below the tracked position itself: the scroll offset must clamp
    // to the new end, and the shorter result screen must still be full.
    const float oldScroll = probe.scrollY;
    probe.rowCount = 32;
    RenderFrame(tableName, probe, oldScroll);
    RenderFrame(tableName, probe, oldScroll);
    RenderFrame(tableName, probe, oldScroll);
    Check(probe.scrollY < oldScroll && Near(probe.scrollY, probe.scrollMaxY),
          "a short refreshed result set clamps the former scroll position to its end");
    Check(!probe.drawn.empty() && probe.drawn.back().index == probe.rowCount - 1,
          "the final search result remains reachable after clamping");
    const int minimumRows = static_cast<int>(probe.viewportHeight / metrics.rowHeight) - 1;
    Check(probe.fullVisibleRows >= minimumRows,
          "the clamped search results still fill the viewport with complete rows");
    Check(Near(WorstPitchError(probe), 0.0f),
          "the final screen retains the clipper pitch after clamping");
    ImGui::DestroyContext();
}

} // namespace

int main() {
    TestRowMetricsKeepEveryCellInsideTheRow();
    TestSpaceForOneDockedResult();
    TestRowRecoversFromAFullyClippedTable();
    TestSelectionUnderFrozenHeader(1.75f);
    TestSelectionUnderFrozenHeader(2.0f);
    TestDrawnPitchTracksTheClipperWhileScrolling(false);
    TestDrawnPitchTracksTheClipperWhileScrolling(false, 16.0f, 0.9f);
    // Sensitivity guard: the same fixture must observe the growth when the heat
    // cell is sized from the whole row instead of the row content box.
    TestDrawnPitchTracksTheClipperWhileScrolling(true);
    if (g_failures == 0) {
        std::puts("All results list row stability tests passed.");
        return 0;
    }
    std::fprintf(stderr, "%d results list row stability test(s) failed.\n", g_failures);
    return 1;
}
