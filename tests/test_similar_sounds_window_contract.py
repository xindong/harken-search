import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
widgets = (ROOT / "src" / "HarkenSearchWidgets.cpp").read_text(encoding="utf-8")
header = (ROOT / "src" / "HarkenSearchWidgets.h").read_text(encoding="utf-8")

start = widgets.index("bool BeginStandaloneWindow")
end = widgets.index("void EndStandaloneWindow", start)
body = widgets[start:end]

assert "ThemeColors::current()" in body
assert "ImGui::SetNextWindowSize(" in body
assert "ImGui::SetNextWindowSizeConstraints(" in body
assert "StandaloneWindowAction::Minimize" in body
assert "StandaloneWindowAction::ToggleMaximize" in body
assert "StandaloneWindowAction::Close" in body
assert "ImGuiWindowFlags_NoSavedSettings" not in body
assert "0x" not in body and "IM_COL32(" not in body

# Normal and maximized windows need separate ini identities so the viewport
# work rectangle never overwrites the user's restored geometry.
assert '"__Maximized"' in body
assert '"StandaloneWindow"' not in body
assert "normalizedId" in body
assert "ImGui::PushID(normalizedId.c_str())" in body

# Drag/maximize/restore geometry is queued before the following Begin. No
# geometry mutation is allowed after drawing for the current frame starts.
assert "bool requestMove = false;" in header
begin_call = body.index("ImGui::Begin(")
pre_begin = body[:begin_call]
post_begin = body[begin_call:]
assert "state->requestMove" in pre_begin
assert "ImGui::SetWindowPos(" not in post_begin
assert "ImGui::SetWindowSize(" not in post_begin
assert "ImGui::SetNextWindowPos(" not in post_begin
assert "ImGui::SetNextWindowSize(" not in post_begin

# The similarity index panel moved out of main.cpp with the task progress UI;
# every whole-file rule below keeps covering both files.
main = "\n".join(
    (ROOT / "src" / name).read_text(encoding="utf-8")
    for name in ("main.cpp", "LibraryTaskProgressUi.cpp")
)
app_state = (ROOT / "src" / "AppState.h").read_text(encoding="utf-8")
production = main + "\n" + app_state
window_header_path = ROOT / "src" / "SimilarSoundsWindow.h"
window_source_path = ROOT / "src" / "SimilarSoundsWindow.cpp"

assert window_header_path.is_file(), "Similar Sounds must expose a narrow window boundary header"
assert window_source_path.is_file(), "Similar Sounds implementation must leave main.cpp"

window_header = window_header_path.read_text(encoding="utf-8")
window = window_source_path.read_text(encoding="utf-8")

for declaration in (
    "void OpenSimilarSoundsWindow(AppState& state);",
    "void InvalidateSimilarSoundsWindow(AppState& state);",
    "void RenderSimilarSoundsWindow(AppState& state);",
):
    assert declaration in window_header

assert '#include "SimilarSoundsWindow.h"' in main
assert '#include "SimilarityQueryService.h"' not in main
assert main.count("aura::ui::OpenSimilarSoundsWindow(infoState)") == 1
assert main.count("aura::ui::InvalidateSimilarSoundsWindow(state)") == 3
assert main.count("aura::ui::RenderSimilarSoundsWindow(state)") == 1

for forbidden in (
    "BEGIN SIMILAR SOUNDS WINDOW",
    "DrawSimilarSoundsActionRow",
    "DrawSimilarSoundsResultsTable",
    "SimilarityWorkflowSnapshot",
    '"##SimilarResultsTable"',
    "MakeSimilarityQueryHandler(state.similaritySearch)",
):
    assert forbidden not in main

assert '#include "WindowsMain.h"' not in window
assert '#include "platform/' not in window

# Task 8A retires the legacy central-list similarity mode. The standalone
# Similar Sounds window keeps its own workflow and row state below.
for retired in (
    "similarModeActive",
    "similarScoreMap",
    "showSimilarPanel",
    "##SimilarBanner",
    "similarQueryFilePath",
    "similarSearchTimeMs",
):
    assert retired not in production

results_start = window.index("static void DrawSimilarSoundsResultsTable")
results_end = window.index("void RenderSimilarSoundsWindow", results_start)
results_table = window[results_start:results_end]

# A result row can be taller than its file-name label because the waveform
# has a minimum height. The selectable must therefore own that explicit row
# height and allow later cell content to overlap without shrinking hit scope.
assert "const float similarRowHeight" in results_table
assert "ImGui::TableNextRow(ImGuiTableRowFlags_None, similarRowHeight)" in results_table
assert "ImGuiSelectableFlags_AllowOverlap" in results_table
assert "ImVec2(0.0f, similarRowHeight)" in results_table
assert "const float waveHeight = similarRowHeight" in results_table
assert "ImGui::Dummy(ImVec2(waveWidth, waveHeight))" in results_table
assert "DrawMiniWaveform(cacheEntry, playPos, waveWidth, waveHeight)" in results_table

# Similar-result rows follow the same playback preference policy as the main
# list. The waveform column owns its click so one gesture cannot both toggle
# row playback and seek.
for required in (
    "const int previousSelectedRow",
    "ImGuiTableColumnFlags_IsHovered",
    "if (!waveColumnHovered)",
    "GetPlaybackAction(state.settings",
    "PlaybackAction::Pause",
    "PlaybackAction::Play",
):
    assert required in results_table

# The mini waveform is not decorative: it overlays one stable hit target over
# both cached and pending waveform states and supports click/drag seek.
for required in (
    "const ImVec2 waveCellMin = ImGui::GetCursorScreenPos()",
    "ImGui::SetCursorScreenPos(waveCellMin)",
    'ImGui::InvisibleButton("##SimilarWaveHit"',
    "const bool waveClicked = ImGui::IsItemClicked()",
    "if (waveClicked) state.similarSoundsSelectedRow = index",
    "ImGui::IsItemActive() || ImGui::IsItemClicked()",
    "state.uiState.lastMiniWaveSeekPos = seekPos",
    "state.audioEngine.seekToPosition(seekPos)",
):
    assert required in results_table

# RequestSearch clears the workflow snapshot immediately. Refresh the local
# render snapshot in the same frame so the previous result set cannot flash
# beneath the newly-started request.
render_start = window.index("void RenderSimilarSoundsWindow")
render = window[render_start:]
body_start = window.index("static void DrawSimilarSoundsBody")
body_end = window.index("static void PollSimilarSoundsWorkflow", body_start)
body = window[body_start:body_end]
action_row = body.index("DrawSimilarSoundsActionRow")
snapshot_refresh = body.index("snapshot = workflow.Snapshot()", action_row)
results_draw = body.index("DrawSimilarSoundsResultsTable", action_row)
assert action_row < snapshot_refresh < results_draw

# RQ-20261022-01: indexing belongs with Similar Sounds, without a second preset.
# Starting the batch invalidates results synchronously, so refresh the render
# snapshot after the index controls too (including a batch that ends this frame).
assert "ImGui::BeginTabItem(L(Main_SimilarSearchTab))" not in main
index_controls = body.index("DrawSimilarityIndexPanel(state,")
index_snapshot_refresh = body.index("snapshot = workflow.Snapshot()", index_controls)
assert action_row < index_controls < index_snapshot_refresh < results_draw
assert main.count('##SimilarPreset') == 0
assert window.count('##SimilarPreset') == 1
index_start = main.index("void DrawSimilarityIndexPanel(AppState& state, bool independentLayout)")
index_end = main.index("std::string ScanDialogLeafName", index_start)
index_panel = main[index_start:index_end]
progress_start = main.index("void DrawSimilarityIndexProgress(AppState& state)")
index_progress = main[progress_start:index_start]
for required in (
    "L(Main_IndexedProgressFmt)",
    "L(Similar_PendingCountFmt)",
    "L(Similar_Recheck)",
    "StartBatchFeatureExtraction(state, true)",
    "const auto batchProgress = state.batchFeatureResults.Snapshot()",
    "const int progress = batchProgress.VisibleProgress()",
    "const int total = std::max(batchProgress.total, 1)",
    "FormatSimilarityCheckingProgress(batchProgress)",
    "DrawUnifiedProgressBar(fraction, ImVec2(-1, 18), progressLabel, true)",
    "state.batchFeatureCancelRequested.store(true)",
    "L(Main_IndexAllDone)",
    "state.dbSwitchInProgress",
    "state.backfillDbGeneration",
):
    assert required in index_panel + index_progress, f"Missing migrated index behavior: {required}"
assert "GetAIEngine().GetAllTasks()" not in index_panel
# REQ-20261120-AI-PANEL-DISTILL: AI 任务计数从面板底部统计行移到「队列」页签标签，
# 标签用 ### 固定 ID，清理已完成任务后 ImGui 不会把用户踢回其他页签。
assert 'snprintf(queueTabLabel, sizeof(queueTabLabel), "%s (%d)###AIQueueTab",' in main
assert "L(Main_BackgroundTasksFmt)" not in main
# Folder-index totals can briefly be stale after switching libraries. The
# analysis controls must count the same audio records as the extraction task.
assert "tryGetFeatureIndexCounts" not in index_panel, "Full-library SQL must not execute on the UI thread"
assert "statistics.SetDatabase(state.currentDbPathUtf8, state.backfillDbGeneration)" in index_panel
assert "statistics.Poll()" in index_panel and "statistics.Request()" in index_panel
assert "state.database.getFileCount()" not in index_panel

# The isolated QA executable must exercise the same batch entry as the button.
qa_host = (ROOT / "src" / "WindowsMain.cpp").read_text(encoding="utf-8")
assert 'cmd == "similar_index"' in qa_host
qa_index = qa_host[qa_host.index('cmd == "similar_index"'):
                   qa_host.index('cmd == "get_state"')]
qa_start = qa_index.split('} else if (action == "start") {', 1)[1].split('} else if (action == "recheck") {', 1)[0]
assert "StartBatchFeatureExtraction(state, true)" in qa_start
assert "PreviewIsolationRootUtf8()" in qa_index
assert "state.batchFeatureCancelRequested.store(true)" in qa_index
assert 'similar.index.start' in index_panel
assert 'similar.index.cancel' in index_progress

# Batch progress must expose the two work classes separately. The progress
# denominator covers the selected work list, while only the saved count
# represents newly analyzed files. One visible action must validate all
# source identities even while a permanently failing file is still pending.
assert index_panel.count('ThemeInspector::RegisterLastItem("similar.index.start")') == 1
assert "aura::ui::ButtonVariant::PrimarySearch" not in index_panel
assert "aura::ui::ButtonVariant::Secondary" in index_panel
idle_index = index_panel[index_panel.index("if (count.CanStart("):]
pending_label = idle_index.index("L(Similar_PendingCountFmt)")
recheck_action = idle_index.index("drawIndexStatusAction(L(Similar_Recheck))")
assert pending_label < recheck_action < idle_index.index("StartBatchFeatureExtraction(state, true)")
assert 'ThemeInspector::RegisterLastItem("similar.index.recheck")' not in index_panel
assert "StartBatchFeatureExtraction(state);" not in index_panel
assert "recheckAll ? HarkenSearch::SimilarityIndexScope::ValidateAll" in main
assert "HarkenSearch::SimilarityIndexScope::PendingOnly" in main
app_state = (ROOT / "src" / "AppState.h").read_text(encoding="utf-8")
assert "batchFeatureSkipped" in app_state
assert "batchFeatureSaved" in app_state
assert "state.batchFeatureSkipped.store(progress.skipped)" in main
assert "state.batchFeatureSaved.store(progress.saved)" in main
assert "state.batchFeatureSkipped.load()" in index_progress
assert "state.batchFeatureSaved.load()" in index_progress
assert "L(Main_SimIndexBuildingFmt)" in index_progress
ledger = json.loads((ROOT / "locale" / "harken.ui.strings.json").read_text(encoding="utf-8"))
progress_copy = next(item for item in ledger["entries"] if item["id"] == "Main_SimIndexBuildingFmt")
assert progress_copy["zh"].count("%d") == 4
assert progress_copy["en"].count("%d") == 4

# The dock host replaced the standalone title bar. Closing either the floating
# dock window or the docked leaf still drops the previous search.
assert "BeginStandaloneWindow" not in render
assert "DrawStandaloneCaptionStrip" not in main[main.index("##FloatingSimilarSounds"):
                                                 main.index("##FloatSimilarSoundsMenu")]
floating_close = main[main.index("if (!similarOpen)"):main.index("if (!similarOpen)") + 500]
docked_similar = main[main.index('leaf.id == "similar-sounds"'):main.index("##DockedUCSBrowser")]
assert "InvalidateSimilarSoundsWindow(state)" in floating_close
assert "InvalidateSimilarSoundsWindow(state)" in docked_similar
invalidate_body = window[window.index("void InvalidateSimilarSoundsWindow"):
                             window.index("static void DrawSimilarAnalysisReport")]
assert "similarSoundsWorkflow->Invalidate()" in invalidate_body
assert "state.similarSoundsLocalReference.reset()" in window

assert "DrawSimilarSoundsActionRow(state, workflow, snapshot, compact)" in body
assert "DrawSimilarSoundsBody(state," in window[window.index("void RenderSimilarSoundsContent"):
                                                 window.index("void RenderSimilarSoundsWindow")]
assert "StandaloneWindowFooter" not in window

# Repeated Find advances around the original reference. Audition/selection
# never becomes an implicit new reference; the main-list selection owns it.
action_impl = window[window.index("static bool DrawSimilarSoundsActionRow"):
                     window.index("static const char* SimilarSoundsBodyMessage")]
for required in (
    "snapshot.batchNumber > 0",
    "Similar_NextBatch",
    "workflow.CancelSearch()",
    "workflow.RequestSearch(searchOptions, 50)",
):
    assert required in action_impl
assert "DrawSimilarSoundsOptions(state, workflow)" in body
for required in (
    "state.similarSoundsLocalReference.reset()",
    "state.similarSoundsLocalReference ?",
):
    assert required in window

# Audition and result selection never substitute the query reference.
reference_impl = window[window.index("static void DrawSimilarReference"):
                        window.index("static bool DrawSimilarSoundsActionRow")]
assert "snapshot.reference.displayName" in reference_impl
assert "similarSoundsSelectedRow" not in reference_impl
assert "snapshot.rows[" not in reference_impl
assert "workflow.SetReference" not in action_impl

# A partial feature-index build cannot publish provisional results as if they
# were final. Starting a batch invalidates rows; Find remains disabled until
# the build finishes and the user explicitly requests a fresh search.
for required in (
    "state.batchFeatureExtracting.load()",
    "Similar_Indexing",
    "state.similarSoundsObservedBatchExtracting",
):
    assert required in window
poll_start = window.index("static void PollSimilarSoundsWorkflow")
poll_end = window.index("void RenderSimilarSoundsContent", poll_start)
batch_transition = window[poll_start:poll_end]
assert "workflow.Invalidate()" in batch_transition

# The main-thread start path also invalidates synchronously, so a very short
# batch cannot finish before the renderer samples its rising edge.
batch_start = main[main.index("void StartBatchFeatureExtraction(AppState& state"):
                   main.index("state.batchFeatureThread = std::thread",
                              main.index("void StartBatchFeatureExtraction(AppState& state"))]
for required in (
    "aura::ui::InvalidateSimilarSoundsWindow(state)",
    "state.batchFeatureExtracting.store(true)",
):
    assert required in batch_start
assert batch_start.index("InvalidateSimilarSoundsWindow(state)") < batch_start.index(
    "state.batchFeatureExtracting.store(true)")

space_start = window.index("ImGui::IsKeyPressed(ImGuiKey_Space, false)")
space_end = window.index("ImGui::PopStyleColor(3)", space_start)
space_handler = window[space_start:space_end]

for required in (
    "Similar_CurrentAudio", "Similar_Find", "Similar_Settings",
    "Similar_ColumnFileName", "Similar_ColumnWaveform",
    "Similar_ColumnDuration", "Similar_ColumnFormat", "Similar_ColumnScore",
    "similarSoundsSelectedRow", "DrawMiniWaveform", "addPendingWaveform",
    "audioEngine.loadFileAsync",
):
    assert required in window

assert "const bool loadedThis = state.audioEngine.isLoaded()" in space_handler
assert "if (!loadedThis)" in space_handler

# Mark the actual visible cell before either the cache-hit or miss branch.
# The set is shared by the result pumps and count-limited eviction.
assert "ImGui::IsRectVisible(ImVec2(waveWidth, waveHeight))" in results_table
assert results_table.index("if (waveVisible) state.visibleFilePaths.insert(row.filePath)") < \
    results_table.index("if (!waveVisible || cacheIt == state.waveformCache.end())")
assert "if (waveVisible) state.addPendingWaveform(row.filePath, true)" in results_table
assert "state.memoryBudget->updateUsage(MemoryBudget::CacheType::Waveform, row.filePath)" in results_table
for filename in ("AppFrameLoop.cpp", "AsyncSearchRefreshMemoryStateAdapter.cpp"):
    consumer = (ROOT / "src" / filename).read_text(encoding="utf-8")
    assert "EvictFallbackMiniWaveform(state)" in consumer
assert "harken::frame::StoreMiniWaveform(state, res)" in main
assert "StoreMiniWaveform(state, result)" in (
    ROOT / "src" / "AppFrameLoop.cpp").read_text(encoding="utf-8")

# Decode completion uses the frame's cross-window visibility set. Checking
# only central searchResults would discard successful Similar Sounds decodes.
frame_loop = (ROOT / "src" / "AppFrameLoop.cpp").read_text(encoding="utf-8")
assert "state.previousVisibleFilePaths.swap(state.visibleFilePaths)" in frame_loop
visibility_start = frame_loop.index("bool isStillVisiblePageItem")
visibility_end = frame_loop.index("const bool isLoadedFileResult", visibility_start)
completion_visibility = frame_loop[visibility_start:visibility_end]
assert "state.visibleFilePaths.find(result.filePath)" in completion_visibility
assert "state.searchResults" in completion_visibility

# AI-panel tabs must remain readable in both dark and light workstation
# themes. Only color tokens change; typography and spacing stay untouched.
ai_tabs_start = main.index("// 标签页 — push readable tab colors")
ai_tabs_end = main.index("ImGui::PopStyleColor(6)", ai_tabs_start)
ai_tabs = main[ai_tabs_start:ai_tabs_end]
for required in (
    "ThemeColors::current()",
    "aiTheme.dialogPanelBG",
    "aiTheme.frameBgBase",
    "aiTheme.controlAccent",
    "ImGuiCol_Text, aiTheme.interfaceText",
):
    assert required in ai_tabs

# Task 7 keeps waveform rendering and audition local to the standalone result
# model while reusing the existing cache and mini renderer.
for required in (
    "state.waveformCache.find(row.filePath)",
    "state.addPendingWaveform(row.filePath, true)",
    "DrawMiniWaveform(cacheEntry, playPos, waveWidth, waveHeight)",
    "GetSmoothedPlaybackPosition(state)",
    "state.audioEngine.getLoadedFilePath() == row.filePath",
    "ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)",
    "ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)",
    "ImGui::IsKeyPressed(ImGuiKey_Space, false)",
    "ImGuiSelectableFlags_AllowDoubleClick",
    "state.audioEngine.loadFileAsync(row.filePath, true)",
    "ScheduleDeferredWaveformDetail(",
    "AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS",
    "state.audioEngine.pause()", "state.audioEngine.play()",
    "state.audioEngine.seekToPosition(0.0f)",
    "MarkFilePlayed(state, row.filePath, row.fileId, true)",
):
    assert required in window

for removed in (
    "similarModeActive", "similarScoreMap", "state.searchResults =",
    "similarSearchTimeMs", "lastSimilarSearchMsg",
    "database.countFilesWithFeatures", "GetShortcutString", "similarQueryFilePath",
    "selectedResultIndex =", "beginAudioTargetFromSearchResult",
    "selectedIndicesSet",
):
    assert removed not in window

# Task 8C keeps the million-record performance gate as an explicit Release
# benchmark. It is intentionally not part of the ordinary CTest suite.
benchmark = (ROOT / "tools" / "similarity_bench.cpp").read_text(encoding="utf-8")
cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")

for required in (
    "1'000'000", "replaceFeatureCache", "kWarmupRuns = 5",
    "kMeasuredRuns = 20", "topK = 50", "std::sort", "p50", "p95", "max",
    "estimated cache bytes", "unicode_paths=100%", "cache_load", "peak_working_set",
    "kCacheLoadGateMs", "kPeakWorkingSetGateBytes", "std::isfinite", "100.0",
):
    assert required in benchmark

assert "add_executable(SimilarityBench" in cmake
assert "tools/similarity_bench.cpp" in cmake
assert "src/SimilaritySearch.cpp" in cmake
assert "tests/test_similarity_search_database_stub.cpp" in cmake
assert "target_link_libraries(SimilarityBench PRIVATE Threads::Threads)" in cmake
assert "add_test(NAME SimilarityBench" not in cmake


def test_independent_similar_dock_and_float_share_one_content_viewport():
    viewport_start = main.index("const auto renderIndependentSimilarSounds")
    viewport = main[viewport_start:main.index("auto renderFunctionDockedModule", viewport_start)]
    floating_start = main.index("if (state.panelSimilarSounds.visible && state.panelSimilarSounds.floating &&")
    floating = main[floating_start:main.index("##FloatSimilarSoundsMenu", floating_start)]
    floating_full = main[floating_start:main.index("RenderSimilarSoundsWindow(state)", floating_start)]
    docked_start = main.index('if (leaf.id == "similar-sounds" && !state.panelSimilarSounds.floating)')
    docked = main[docked_start:main.index("if (!open)", docked_start)]
    assert 'beginDockContentViewport("similar-sounds"' in viewport
    assert "RenderSimilarSoundsContent(state, true" in viewport
    assert "renderIndependentSimilarSounds(" in floating_full
    assert "renderIndependentSimilarSounds(" in docked
    assert "TitleBarRect()" in floating_full
    assert "StandaloneWindowFooter" not in floating_full
    assert "useShellFooter" not in viewport
    assert "similarShell.contentMin" in docked and "similarShell.contentMax" in docked
    assert '&similarOpen, "similar-sounds")' in floating
    assert "similarContentInset" not in docked
    assert "similarDl->AddRect(" not in docked
    assert main.count("aura::ui::RenderSimilarSoundsContent(state);") == 1


def test_independent_similar_layout_is_separate_from_theme_colors():
    for section in (body, results_table):
        assert "sharedPanelStyle && !independentLayout" in section
    assert "sharedPanelLayout ? ImGuiTableFlags_None : ImGuiTableFlags_BordersOuter" in results_table
    assert "tableBody = sharedPanelStyle ? infoSurface : theme.resultsBG" in results_table
    assert "tableHeader = sharedPanelStyle" in results_table
    assert "TransportContrast::ForSurface(theme.resultsText, stripedBody)" in results_table
    assert "independentLayout || !sharedSimilarStyle" in index_panel
    assert index_panel.count("if (showSeparators) ImGui::Separator();") == 2
    assert "DrawSimilarityIndexPanel(state, independentLayout)" in body


def test_action_row_wraps_search_cancel_and_disclosure():
    assert "searching ? L(Cancel)" in action_impl
    assert "similar::DrawHeader(available, referenceMin, control.actionSize.x, control.settingsSize.x," in action_impl
    assert "similar::DrawSettingsDisclosure(state.similarSoundsMoreExpanded" in action_impl
    assert "TriggerSimilarSoundsAction(state, workflow, searching)" in action_impl
    assert "ImGui::BeginDisabled(disabled)" in action_impl
    assert 'control.caption + "###SimilarSearchAction"' in action_impl


def test_default_panel_hides_details_and_preserves_results_interactions():
    detail_section = body.split("if (state.similarSoundsMoreExpanded)", 1)[1]
    assert 'BeginChild("##SimilarMoreContent"' in detail_section
    assert "DrawSimilarSoundsOptions(state, workflow)" in detail_section
    assert "DrawSimilarityIndexPanel(state, independentLayout)" in detail_section
    assert body.index("if (indexing) DrawSimilarityIndexProgress(state)") < body.index(
        "if (state.similarSoundsMoreExpanded)")
    assert 'ThemeInspector::RegisterLastItem("similar.status")' in body
    assert "similar::ResultColumnCount(showDetails)" in results_table
    assert 'ImGui::BeginTable("##SimilarResultsTable", columnCount' in results_table
    assert "ImGui::TableSetColumnIndex(scoreColumn)" in results_table
    assert "const bool scrollColumns = tableAvailable.x < rowWidth" in results_table
    assert "waveColumnHovered" in results_table
    assert "if (showDetails) {" in results_table
    assert "similar::ResetDisclosureOnClose(" in render
    assert "similar::ResetDisclosureOnClose(" in window.split(
        "void OpenSimilarSoundsWindow", 1)[1].split("void InvalidateSimilarSoundsWindow", 1)[0]
    assert "similarSoundsMoreExpanded" not in main
    for label in ("Similar_Settings", "Similar_ResultCountFmt", "Similar_FindShort",
                  "Similar_NextBatchShort", "Similar_CancelShort"):
        row = next(item for item in ledger["entries"] if item["id"] == label)
        assert all(row[language] for language in ("zh", "en", "ja"))


# Finder can start the app with cwd=/, so every CLAP consumer must use
# the same application-relative path.
utils = (ROOT / "src" / "Utils.cpp").read_text(encoding="utf-8")
model_path = utils.split("std::string GetSimilarityModelDirUtf8()", 1)[1].split("}", 1)[0]
assert "#ifdef __APPLE__" in model_path
assert 'Platform::GetExeDir() + "/models/clap"' in model_path
assert main.count("GetSimilarityModelDirUtf8()") == 2
assert window.count("GetSimilarityModelDirUtf8()") == 2


def test_short_panel_keeps_reference_and_actions_outside_results_scroll():
    assert "similar::NeedsCompactHeader" in body
    assert body.index("DrawSimilarSoundsActionRow(state, workflow, snapshot, compact)") < body.index(
        'ImGui::BeginChild("##SimilarScrollableContent"'
    )
    assert "ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse" in body
    assert body.index('ImGui::BeginChild("##SimilarScrollableContent"') < body.index(
        "DrawSimilarSoundsResultsTable(state, snapshot, windowFocused, independentLayout)"
    )



def test_settings_gear_and_headline_free_results():
    assert "L(Similar_Results)" not in window
    assert "L(Similar_More)" not in window and "L(Similar_Less)" not in window
    assert "TextInk::Paint(ICON_LC_SETTINGS, ink," in action_impl
    assert "expanded ? ButtonVariant::Selected : ButtonVariant::Quiet" in action_impl
    assert 'RegisterLastItem("similar.settings", name)' in action_impl
    assert "ImGui::IsItemFocused() && ImGui::GetIO().NavVisible" in action_impl
    assert 'ImGui::SetTooltip("%s", name)' in action_impl
    assert 'SetTooltipUngated("%s", name)' in action_impl
    assert body.index('BeginChild("##SimilarMoreContent"') < body.index("L(Similar_ResultCountFmt)")
    assert body.index("L(Similar_ResultCountFmt)") < body.index(
        "DrawSimilarSoundsResultsTable(state, snapshot, windowFocused, independentLayout)"
    )
    assert "similar::MeasureHeaderActions(available, compact, actionLabel, shortAction)" in action_impl


if __name__ == "__main__":
    test_independent_similar_dock_and_float_share_one_content_viewport()
    test_independent_similar_layout_is_separate_from_theme_colors()
    test_action_row_wraps_search_cancel_and_disclosure()
    test_default_panel_hides_details_and_preserves_results_interactions()
    test_short_panel_keeps_reference_and_actions_outside_results_scroll()
    test_settings_gear_and_headline_free_results()
