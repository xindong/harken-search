#include "SimilarSoundsWindow.h"
#include "SimilarSoundsHeaderLayout.h"

#include "AppState.h"
#include "HarkenSearchWidgets.h"
#include "HarkenSearchMetrics.h"
#include "DockNativeCaptionBridge.h"
#include "imgui_internal.h"
#include "Localization.h"
#include "MemoryBudget.h"
#include "SimilarityQueryV2.h"
#include "SimilarAnalysisReportLayout.h"
#include "Utils.h"
#include "Theme.h"
#include "ThemeInspector.h"
#include "UIRenderer.h"
#include "ui/TextInk.h"
#include "ui/TransportContrast.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace aura::ui {

namespace {
constexpr float kContentPadding = 12.0f;
constexpr float kItemGap = 8.0f;

ImVec4 SimilarSecondaryText(const AppState& state) {
    const auto& theme = ThemeColors::current();
    if (state.settings.theme == AppTheme::Custom ||
        state.settings.useCustomColors || ThemeColors::customized()) {
        return theme.resultsSecondaryText;
    }
    return TransportContrast::ForSurface(
        theme.resultsSecondaryText, theme.metadataPanelBG, 6.0);
}
}

static std::optional<HarkenSearch::SimilarityReference> ResolveCurrentSimilarityReference(AppState& state) {
    auto fromRecord = [](const AudioRecord& record)
        -> std::optional<HarkenSearch::SimilarityReference> {
        if (record.id <= 0 || record.filePath.empty()) return std::nullopt;
        HarkenSearch::SimilarityReference reference;
        reference.fileId = record.id;
        reference.filePath = record.filePath;
        reference.displayName = !record.displayName.empty()
            ? record.displayName
            : (!record.fileName.empty() ? record.fileName : record.filePath);
        return reference;
    };

    if (state.selectedResultIndex >= 0 &&
        state.selectedResultIndex < static_cast<int>(state.searchResults.size())) {
        if (auto reference = fromRecord(state.searchResults[state.selectedResultIndex])) {
            return reference;
        }
    }
    if (state.currentFileId <= 0) return std::nullopt;
    for (const AudioRecord& record : state.searchResults) {
        if (record.id == state.currentFileId) return fromRecord(record);
    }
    return fromRecord(state.database.getFileById(state.currentFileId));
}

static bool TriggerSimilarSoundsAction(
    AppState& state,
    HarkenSearch::SimilarityWorkflow& workflow,
    bool searching);

std::string WrapSimilarSoundsLabel(const char* text, float width) {
    const float wrapWidth = std::max(1.0f, std::floor(width));
    if (ImGui::CalcTextSize(text).x <= wrapWidth) return text;
    std::string wrapped;
    const char* end = text + std::strlen(text);
    while (text < end) {
        const char* next = ImGui::GetFont()->CalcWordWrapPosition(
            ImGui::GetFontSize(), text, end, wrapWidth);
        if (next <= text) next = text + 1;
        while (next < end && (*next & 0xc0) == 0x80) ++next;
        if (!wrapped.empty()) wrapped += '\n';
        wrapped.append(text, next);
        while (next < end && (*next == ' ' || *next == '\t')) ++next;
        text = next;
    }
    return wrapped;
}

static std::string SimilarButtonCaption(const char* label, float available) {
    return WrapSimilarSoundsLabel(label, available - 2.0f * ImGui::GetStyle().FramePadding.x);
}

static void DrawSimilarReference(const HarkenSearch::SimilarityWorkflowSnapshot& snapshot,
                                 float width, float height) {
    ImGui::BeginGroup();
    const char* label = L(Similar_CurrentAudio);
    const float labelWidth = ImGui::CalcTextSize(label).x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    float fileWidth = width;
    if (width >= labelWidth + spacing + 3.0f * ImGui::GetFontSize()) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        fileWidth -= labelWidth + spacing;
    }
    const ImVec2 textMin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(fileWidth, height));
    const ImVec2 textMax(textMin.x + fileWidth, textMin.y + height);
    const char* currentName = snapshot.reference.displayName.empty()
        ? "—" : snapshot.reference.displayName.c_str();
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
        ImVec2(textMin.x, textMin.y + (height - ImGui::GetTextLineHeight()) * 0.5f),
        textMax, textMax.x, currentName, nullptr, nullptr);
    if (!snapshot.reference.displayName.empty() && ImGui::IsItemHovered() &&
        ImGui::CalcTextSize(currentName).x > fileWidth) {
        HarkenSearch::SetTooltip("%s", currentName);
    }
    ImGui::EndGroup();
    ThemeInspector::RegisterLastItem("similar.reference");
}

static bool DrawSimilarSoundsActionRow(
    AppState& state,
    HarkenSearch::SimilarityWorkflow& workflow,
    const HarkenSearch::SimilarityWorkflowSnapshot& snapshot,
    bool compact) {
    const bool searching = snapshot.status == HarkenSearch::SimilarityWorkflowStatus::Searching;
    const bool indexing = state.batchFeatureExtracting.load();
    const bool hasReference = snapshot.status != HarkenSearch::SimilarityWorkflowStatus::NoSelection;
    const char* actionLabel = searching ? L(Cancel) :
        (snapshot.batchNumber > 0 ? L(Similar_NextBatch) : L(Similar_Find));
    if (compact) {
        // Preserve the requested font size while using the available space for labels.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
    }
    const float height = std::max(ImGui::GetFrameHeight(), aura::ui::metrics::kHeightMd);
    const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const bool compactAction = compact || ImGui::CalcTextSize(actionLabel).x +
        2.0f * ImGui::GetStyle().FramePadding.x > available;
    const char* shortAction = searching ? L(Similar_CancelShort) :
        (snapshot.batchNumber > 0 ? L(Similar_NextBatchShort) : L(Similar_FindShort));
    std::string action = SimilarButtonCaption(compactAction ? shortAction : actionLabel, available);
    std::string more = SimilarButtonCaption(L(Similar_More), available);
    std::string less = SimilarButtonCaption(L(Similar_Less), available);
    const ImVec2 actionSize = aura::ui::FittedActionButtonSize(action.c_str(), ImVec2(0.0f, height));
    const auto disclosureSize = [&] {
        const auto expandedSize = aura::ui::FittedActionButtonSize(less.c_str(), ImVec2(0.0f, height));
        const auto collapsedSize = aura::ui::FittedActionButtonSize(more.c_str(), ImVec2(0.0f, height));
        return ImVec2(std::max(expandedSize.x, collapsedSize.x), std::max(expandedSize.y, collapsedSize.y));
    };
    ImVec2 moreSize = disclosureSize();
    if (compact && actionSize.x + spacing + moreSize.x > available) {
        // Put the disclosure caption first when there is no room for its arrow.
        const auto withoutArrow = [](const char* label) {
            std::string caption(label);
            for (const std::string_view marker : {" ▾", " ▴"}) {
                if (caption.size() >= marker.size() &&
                    caption.compare(caption.size() - marker.size(), marker.size(), marker) == 0) {
                    caption.resize(caption.size() - marker.size());
                    break;
                }
            }
            return caption;
        };
        more = withoutArrow(L(Similar_More));
        less = withoutArrow(L(Similar_Less));
        moreSize = disclosureSize();
    }
    const float referenceMin = ImGui::CalcTextSize(L(Similar_CurrentAudio)).x +
        spacing + 6.0f * ImGui::GetFontSize();

    const auto& theme = ThemeColors::current();
    const ImVec4 actionSurface = TransportContrast::Over(
        theme.metadataPanelBG, ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, actionSurface);
    bool searchChanged = false;
    if (ImGui::BeginChild("##SimilarActionRow", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const auto drawReference = [&](float width) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                TransportContrast::ForSurface(theme.metadataPanelText, actionSurface, 4.7));
            DrawSimilarReference(snapshot, width, compact ? ImGui::GetTextLineHeight() : height);
            ImGui::PopStyleColor();
        };
        const auto drawMore = [&] {
            similar::DrawDisclosure(state.similarSoundsMoreExpanded, more, less, moreSize,
                [](const char* label, const ImVec2& size) {
                    return aura::ui::ActionButton(label, size, aura::ui::ButtonVariant::Quiet);
                });
            ThemeInspector::RegisterLastItem("similar.more");
        };
        const auto drawSearch = [&] {
            action += "###SimilarSearchAction";
            const bool disabled = !searching && (indexing || !hasReference);
            ImGui::BeginDisabled(disabled);
            const auto variant = searching ? aura::ui::ButtonVariant::Quiet :
                disabled ? aura::ui::ButtonVariant::DisabledSearch : aura::ui::ButtonVariant::PrimarySearch;
            if (aura::ui::ActionButton(action.c_str(), actionSize, variant)) {
                searchChanged = TriggerSimilarSoundsAction(state, workflow, searching);
            }
            ImGui::EndDisabled();
            ThemeInspector::RegisterLastItem("similar.action");
            if (compactAction && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                aura::ui::Tooltip(actionLabel);
        };
        similar::DrawHeader(available, referenceMin, actionSize.x, moreSize.x,
                            drawReference, drawSearch, drawMore, compact);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (compact) ImGui::PopStyleVar(2);
    return searchChanged;
}

static void DrawSimilarSoundsOptions(AppState& state, HarkenSearch::SimilarityWorkflow& workflow) {
    const bool deepChanged = aura::ui::Toggle("##SimilarDeep", &state.similarSoundsDeep);
    ThemeInspector::RegisterLastItem("similar.options.deep");
    const bool toggleHovered = ImGui::IsItemHovered();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("%s", L(Similar_DeepThink));
    if (toggleHovered || ImGui::IsItemHovered()) aura::ui::Tooltip(L(Similar_DeepHint));
    const char* presets[] = {L(Similar_PresetBalanced), L(Similar_PresetTimbre),
        L(Similar_PresetRhythm), L(Similar_PresetPitch), L(Similar_PresetSpectral)};
    int preset = static_cast<int>(state.similarSoundsPreset);
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x,
        std::max(132.0f, ImGui::CalcTextSize(presets[std::clamp(preset, 0, 4)]).x + 40.0f)));
    const bool presetChanged = aura::ui::Combo("##SimilarPreset", &preset, presets, IM_ARRAYSIZE(presets),
                                               aura::ui::ComboVariant::Flat);
    ThemeInspector::RegisterLastItem("similar.options.preset");
    if (presetChanged) state.similarSoundsPreset = static_cast<SimilarityPreset>(preset);
    if (deepChanged || presetChanged) {
        workflow.Invalidate();
        state.similarSoundsSelectedRow = -1;
        state.settingsDirty = true;
        state.settingsDirtyAt = ImGui::GetTime();
    }
}

static bool TriggerSimilarSoundsAction(
    AppState& state,
    HarkenSearch::SimilarityWorkflow& workflow,
    bool searching) {
    if (searching) {
        workflow.CancelSearch();
        state.similarSoundsSelectedRow = -1;
        return true;
    }
    state.similarSoundsSelectedRow = -1;
    HarkenSearch::SimilarityOptions searchOptions;
    searchOptions.mode = HarkenSearch::SimilarityMode::Substitute;
    searchOptions.deep = state.similarSoundsDeep;
    searchOptions.preset = state.similarSoundsPreset;
    return workflow.RequestSearch(searchOptions, 50);
}

static const char* SimilarSoundsBodyMessage(
    const HarkenSearch::SimilarityWorkflowSnapshot& snapshot,
    bool indexing) {
    if (indexing) return L(Similar_Indexing);
    if (snapshot.status == HarkenSearch::SimilarityWorkflowStatus::NoSelection) {
        return L(Similar_NoSelection);
    }
    if (snapshot.status == HarkenSearch::SimilarityWorkflowStatus::Error) {
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::DatabaseUnavailable) {
            return L(Similar_DatabaseError);
        }
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::ReferenceUnreadable) {
            return L(Similar_ReadError);
        }
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::ModelUnavailable) return L(Similar_ModelUnavailable);
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::IndexRequired) return L(Similar_IndexRequired);
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::SearchFailed) return L(Similar_SearchFailed);
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::Cancelled) return L(Similar_Cancelled);
        if (snapshot.error == HarkenSearch::SimilarityWorkflowError::NoMoreCandidates) return L(Similar_NoMoreCandidates);
        return L(Similar_NoResults);
    }
    if (snapshot.status != HarkenSearch::SimilarityWorkflowStatus::Searching &&
        snapshot.rows.empty()) {
        return L(Similar_NoResults);
    }
    return nullptr;
}

static void ToggleSimilarSoundsAudition(
    AppState& state,
    const HarkenSearch::SimilarityDisplayRow& row) {
    const bool loadedThis = state.audioEngine.isLoaded() &&
        state.audioEngine.getLoadedFilePath() == row.filePath;
    if (!loadedThis) {
        state.audioEngine.loadFileAsync(row.filePath, true);
        ScheduleDeferredWaveformDetail(state, row.filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    } else if (state.audioEngine.isPlaying()) {
        state.audioEngine.pause();
    } else {
        if (state.audioEngine.getPlaybackPosition() >= 0.99f) {
            state.audioEngine.seekToPosition(0.0f);
        }
        state.audioEngine.play();
    }
    MarkFilePlayed(state, row.filePath, row.fileId, true);
}

static void DrawSimilarSoundsResultsTable(
    AppState& state,
    const HarkenSearch::SimilarityWorkflowSnapshot& snapshot,
    bool windowFocused,
    bool independentLayout) {
    const ThemeColorScheme& theme = ThemeColors::current();
    const bool sharedPanelStyle = state.settings.theme != AppTheme::Custom &&
        !state.settings.useCustomColors && !ThemeColors::customized();
    const bool sharedPanelLayout = sharedPanelStyle && !independentLayout;
    const ImVec4 infoSurface = theme.metadataPanelBG;
    const ImVec4 tableBody = sharedPanelStyle ? infoSurface : theme.resultsBG;
    const ImVec4 tableHeader = sharedPanelStyle
        ? ImLerp(infoSurface, theme.toolbarBG, 0.14f) : theme.resultsHeaderBG;
    const ImVec4 stripedBody = ImLerp(
        tableBody, sharedPanelStyle ? theme.resultsBG : theme.resultsHeaderBG, 0.32f);
    // Custom result colors can be dark even when the surrounding tool is light.
    const ImVec4 headerInk = sharedPanelStyle ? ImVec4{} :
        TransportContrast::ForSurface(theme.resultsText, tableHeader);
    const ImVec4 rowInk = sharedPanelStyle ? ImVec4{} :
        TransportContrast::ForSurface(theme.resultsText, tableBody);
    const ImVec4 stripedInk = sharedPanelStyle ? ImVec4{} :
        TransportContrast::ForSurface(theme.resultsText, stripedBody);
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, tableHeader);
    ImGui::PushStyleColor(ImGuiCol_TableRowBg, tableBody);
    ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, stripedBody);
    if (sharedPanelStyle) {
        ImVec4 edge = ThemeColors::infoPanelDockEdge(theme);
        edge.w = 0.45f;
        ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, edge);
        edge.w = 0.18f;
        ImGui::PushStyleColor(ImGuiCol_TableBorderLight, edge);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, tableBody);
    }
    if (sharedPanelLayout) {
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(kItemGap, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
    }
    ImGuiTableFlags flags = (sharedPanelLayout ? ImGuiTableFlags_None : ImGuiTableFlags_BordersOuter) |
        ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
        ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    const float similarRowHeight = std::max(
        24.0f, static_cast<float>(state.settings.rowHeight));
    constexpr float minimumTableWidth = 360.0f;
    const ImVec2 tableAvailable = ImGui::GetContentRegionAvail();
    const bool showDetails = state.similarSoundsMoreExpanded;
    const int columnCount = similar::ResultColumnCount(showDetails);
    const int scoreColumn = columnCount - 1;
    const float rowWidth = showDetails
        ? std::max(minimumTableWidth, 23.0f * ImGui::GetFontSize())
        : std::max(180.0f, 13.0f * ImGui::GetFontSize());
    // At the floating window's smallest size, keep the headers and wave
    // readable and let the existing results table scroll across its columns.
    const bool scrollColumns = tableAvailable.x < rowWidth;
    if (scrollColumns) flags |= ImGuiTableFlags_ScrollX;
    const float tableHeight = std::max(tableAvailable.y,
        similarRowHeight + 2.0f * ImGui::GetFrameHeightWithSpacing());
    if (ImGui::BeginTable("##SimilarResultsTable", columnCount, flags, ImVec2(0.0f, tableHeight),
            scrollColumns ? rowWidth : 0.0f)) {
        ImGui::TableSetupColumn(L(Similar_ColumnFileName),
            ImGuiTableColumnFlags_WidthStretch, 2.5f);
        ImGui::TableSetupColumn(L(Similar_ColumnWaveform),
            ImGuiTableColumnFlags_WidthStretch, 1.8f);
        if (showDetails) {
            ImGui::TableSetupColumn(L(Similar_ColumnDuration),
                ImGuiTableColumnFlags_WidthFixed,
                std::max(84.0f, ImGui::CalcTextSize("00:00:00.00").x));
            ImGui::TableSetupColumn(L(Similar_ColumnFormat),
                ImGuiTableColumnFlags_WidthFixed, std::max(
                    ImGui::CalcTextSize(L(Similar_ColumnFormat)).x, ImGui::CalcTextSize("FLAC").x));
        }
        const float scoreTextWidth = ImGui::CalcTextSize("100.0").x;
        const float scoreHeaderWidth = ImGui::CalcTextSize(L(Similar_ColumnScore)).x;
        const float scoreWidth = showDetails ? std::max(scoreTextWidth, scoreHeaderWidth) :
            std::max(scoreTextWidth, std::min(scoreHeaderWidth, std::max(rowWidth, tableAvailable.x) * 0.35f));
        ImGui::TableSetupColumn(L(Similar_ColumnScore), ImGuiTableColumnFlags_WidthFixed, scoreWidth);
        const LStr headers[] = {
            LStr::Similar_ColumnFileName, LStr::Similar_ColumnWaveform,
            LStr::Similar_ColumnDuration, LStr::Similar_ColumnFormat, LStr::Similar_ColumnScore
        };
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        for (int column = 0; column <= scoreColumn; ++column) {
            ImGui::TableSetColumnIndex(column);
            const char* label = GetLocalizedString(headers[column == scoreColumn ? 4 : column]);
            const std::string caption = WrapSimilarSoundsLabel(label, ImGui::GetContentRegionAvail().x);
            if (!sharedPanelStyle) ImGui::PushStyleColor(ImGuiCol_Text, headerInk);
            ImGui::TableHeader(caption.c_str());
            if (!sharedPanelStyle) ImGui::PopStyleColor();
            if (column == scoreColumn && ImGui::IsItemHovered()) {
                aura::ui::Tooltip(L(Similar_ScoreTooltip));
            }
        }

        for (int index = 0; index < static_cast<int>(snapshot.rows.size()); ++index) {
            const HarkenSearch::SimilarityDisplayRow& row = snapshot.rows[index];
            ImGui::PushID(row.filePath.c_str());
            ImGui::TableNextRow(ImGuiTableRowFlags_None, similarRowHeight);
            ImGui::TableSetColumnIndex(0);
            if (!sharedPanelStyle) {
                const int strip = ImGui::GetCurrentTable()->RowBgColorCounter & 1;
                ImGui::PushStyleColor(ImGuiCol_Text, strip ? stripedInk : rowInk);
            }
            const int previousSelectedRow = state.similarSoundsSelectedRow;
            if (ImGui::Selectable(row.fileName.c_str(),
                    state.similarSoundsSelectedRow == index,
                    ImGuiSelectableFlags_SpanAllColumns |
                        ImGuiSelectableFlags_AllowDoubleClick |
                        ImGuiSelectableFlags_AllowOverlap,
                    ImVec2(0.0f, similarRowHeight))) {
                const bool waveColumnHovered =
                    (ImGui::TableGetColumnFlags(1) & ImGuiTableColumnFlags_IsHovered) != 0;
                const bool wasPlaying = state.audioEngine.isPlaying();
                const bool selectionChanged = previousSelectedRow != index;
                state.similarSoundsSelectedRow = index;
                if (!waveColumnHovered) {
                    state.uiState.pendingMiniWaveSeekPos = -1.0f;
                    const bool loadedThis = state.audioEngine.isLoaded() &&
                        state.audioEngine.getLoadedFilePath() == row.filePath;
                    const PlaybackAction action = GetPlaybackAction(state.settings,
                        wasPlaying, selectionChanged,
                        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
                    if (action == PlaybackAction::Pause) {
                        state.audioEngine.pause();
                    } else if (action == PlaybackAction::Play) {
                        if (!loadedThis || state.audioEngine.isLoadFilePending()) {
                            state.audioEngine.loadFileAsync(row.filePath, true);
                            ScheduleDeferredWaveformDetail(
                                state, row.filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
                        } else {
                            if (state.audioEngine.getPlaybackPosition() >= 0.99f) {
                                state.audioEngine.seekToPosition(0.0f);
                            }
                            state.audioEngine.play();
                        }
                        MarkFilePlayed(state, row.filePath, row.fileId, true);
                    }
                }
            }
            if (ThemeInspector::IsCollecting()) {
                const ImVec2 rowMin = ImGui::GetItemRectMin();
                const ImVec2 rowMax = ImGui::GetItemRectMax();
                const ImRect fileCell = ImGui::TableGetCellBgRect(ImGui::GetCurrentTable(), 0);
                ThemeInspector::RegisterZone(ImVec2(std::max(rowMin.x, fileCell.Min.x), rowMin.y),
                    ImVec2(std::min(rowMax.x, fileCell.Max.x), rowMax.y),
                    ("similar.result.file." + std::to_string(index)).c_str());
            }
            // Keep waveform scrubbing on its own active item below. A filename
            // drag transfers this result, regardless of the main list selection.
            if (ImGui::IsItemActive() &&
                ImGui::IsMouseDragging(ImGuiMouseButton_Left, 10.0f)) {
                StartAudioFileDrag(state, row.filePath);
            }
            const bool waveColumnVisible = ImGui::TableSetColumnIndex(1);
            const bool loadedThis = state.audioEngine.isLoaded() &&
                state.audioEngine.getLoadedFilePath() == row.filePath;
            const float playPos = loadedThis
                ? GetSmoothedPlaybackPosition(state) : -1.0f;
            const float waveWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            const float waveHeight = similarRowHeight;
            const ImVec2 waveCellMin = ImGui::GetCursorScreenPos();
            const bool waveVisible = waveColumnVisible &&
                ImGui::IsRectVisible(ImVec2(waveWidth, waveHeight));
            if (waveVisible) state.visibleFilePaths.insert(row.filePath);
            const auto cacheIt = state.waveformCache.find(row.filePath);
            if (!waveVisible || cacheIt == state.waveformCache.end()) {
                if (waveVisible) state.addPendingWaveform(row.filePath, true);
                ImGui::Dummy(ImVec2(waveWidth, waveHeight));
            } else {
                if (state.memoryBudget)
                    state.memoryBudget->updateUsage(MemoryBudget::CacheType::Waveform, row.filePath);
                const WaveformData& cacheEntry = cacheIt->second;
                DrawMiniWaveform(cacheEntry, playPos, waveWidth, waveHeight);
            }
            ImGui::SetCursorScreenPos(waveCellMin);
            ImGui::InvisibleButton("##SimilarWaveHit", ImVec2(waveWidth, waveHeight));
            if (ThemeInspector::IsCollecting())
                ThemeInspector::RegisterLastItem(("similar.result.wave." + std::to_string(index)).c_str());
            const bool waveClicked = ImGui::IsItemClicked();
            if (waveClicked) state.similarSoundsSelectedRow = index;
            if (ImGui::IsItemActive() || ImGui::IsItemClicked()) {
                const float seekPos = std::clamp(
                    (ImGui::GetMousePos().x - waveCellMin.x) / waveWidth, 0.0f, 1.0f);
                if (!loadedThis) {
                    if (ImGui::IsItemClicked()) {
                        state.uiState.pendingMiniWaveSeekPos = -1.0f;
                        state.uiState.miniWaveSeekApplied = true;
                        state.uiState.miniWaveSeekTargetPath = row.filePath;
                        state.uiState.lastMiniWaveSeekPos = seekPos;
                        state.audioEngine.loadFileAsync(row.filePath, true);
                        ScheduleDeferredWaveformDetail(
                            state, row.filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
                        MarkFilePlayed(state, row.filePath, row.fileId, true);
                        state.audioEngine.seekToPosition(seekPos);
                    }
                } else if (ImGui::IsItemClicked()) {
                    state.uiState.pendingMiniWaveSeekPos = -1.0f;
                    state.uiState.miniWaveSeekApplied = true;
                    state.uiState.miniWaveSeekTargetPath.clear();
                    state.uiState.lastMiniWaveSeekPos = seekPos;
                    state.audioEngine.seekToPosition(seekPos);
                    if (!state.audioEngine.isPlaying()) state.audioEngine.play();
                } else if (std::abs(seekPos - state.uiState.lastMiniWaveSeekPos) > 0.002f) {
                    state.uiState.lastMiniWaveSeekPos = seekPos;
                    state.audioEngine.seekToPosition(seekPos);
                }
            }
            const auto alignRowText = [&](const char* text) {
                if (!sharedPanelLayout || !text) return;
                const ImVec2 screen = ImGui::GetCursorScreenPos();
                const float local = ImGui::GetCursorPosY();
                const float target = TextInk::LabelOrigin(
                    ImRect(screen, ImVec2(screen.x + 1.0f, screen.y + similarRowHeight)),
                    text, ImVec2(0.0f, 0.5f)).y;
                ImGui::SetCursorPosY(local + (target - screen.y));
            };
            char scoreText[16];
            std::snprintf(scoreText, sizeof(scoreText), "%d", static_cast<int>(
                std::clamp(row.similarity, 0.0f, 1.0f) * 100.0f + 0.5f));
            if (showDetails) {
                const std::string durationText = FormatTime(row.durationSeconds);
                const char* formatText = row.format.empty() ? "-" : row.format.c_str();
                ImGui::TableSetColumnIndex(2);
                alignRowText(durationText.c_str());
                ImGui::TextUnformatted(durationText.c_str());
                ImGui::TableSetColumnIndex(3);
                alignRowText(formatText);
                ImGui::TextUnformatted(formatText);
            }
            ImGui::TableSetColumnIndex(scoreColumn);
            alignRowText(scoreText);
            ImGui::TextUnformatted(scoreText);
            if (!sharedPanelStyle) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && row.breakdown.valid && HarkenSearch::BeginTooltip()) {
                ImGui::TextUnformatted(L(Similar_ScoreTooltip));
                const char* dimensions[] = {L(Similar_DimCategory),L(Similar_DimTimbre),L(Similar_DimEnvelope),L(Similar_DimRhythm),L(Similar_DimPitch),L(Similar_DimDuration)};
                for (size_t dimension = 0; dimension < 6; ++dimension) {
                    if (row.breakdown.weights[dimension] > 0) {
                        ImGui::Text("%s  %.0f / 100  (%.0f%%)",dimensions[dimension],100*row.breakdown.parts[dimension],100*row.breakdown.weights[dimension]);
                    }
                }
                ImGui::EndTooltip();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (windowFocused && !ImGui::GetIO().WantTextInput &&
        state.similarSoundsSelectedRow >= 0 &&
        state.similarSoundsSelectedRow < static_cast<int>(snapshot.rows.size()) &&
        ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        const HarkenSearch::SimilarityDisplayRow& row =
            snapshot.rows[state.similarSoundsSelectedRow];
        // ProcessKeybindings runs before this standalone window. Let its
        // global transport toggle an already-loaded row only once.
        const bool loadedThis = state.audioEngine.isLoaded() &&
            state.audioEngine.getLoadedFilePath() == row.filePath;
        if (!loadedThis) {
            ToggleSimilarSoundsAudition(state, row);
        }
    }
    if (sharedPanelLayout) ImGui::PopStyleVar(2);
    if (sharedPanelStyle) ImGui::PopStyleColor(3);
    ImGui::PopStyleColor(3);
}

void OpenSimilarSoundsWindow(AppState& state) {
    similar::ResetDisclosureOnClose(state.panelSimilarSounds.visible, state.similarSoundsMoreExpanded);
    if (!state.panelSimilarSounds.visible) {
        state.batchFeatureCompletionNotice.store(false);
    }
    if (!state.similarSoundsWorkflow) {
        state.similarSoundsWorkflow =
            std::make_unique<HarkenSearch::SimilarityWorkflow>(
                HarkenSearch::MakeSimilarityQueryV2Handler(GetSimilarityModelDirUtf8()));
    }
    state.panelSimilarSounds.visible = true;
    if (const auto* group = state.dockTabGroups.Find("similar-sounds")) {
        state.dockTabGroups.Select(group->id, "similar-sounds");
        state.settingsDirty = true;
        state.settingsDirtyAt = ImGui::GetTime();
        return;
    }
    state.panelSimilarSounds.floating = true;
    state.panelSimilarSounds.wasDragging = false;
    if (state.panelSimilarSounds.floatW < 220.0f) state.panelSimilarSounds.floatW = 640.0f;
    if (state.panelSimilarSounds.floatH < 180.0f) state.panelSimilarSounds.floatH = 560.0f;
    if (state.panelSimilarSounds.floatX < 80.0f) state.panelSimilarSounds.floatX = 420.0f;
    if (state.panelSimilarSounds.floatY < 40.0f) state.panelSimilarSounds.floatY = 120.0f;
    state.similarSoundsWindow.restorePos = ImVec2(state.panelSimilarSounds.floatX, state.panelSimilarSounds.floatY);
    state.similarSoundsWindow.restoreSize = ImVec2(state.panelSimilarSounds.floatW, state.panelSimilarSounds.floatH);
    aura::ui::OpenStandaloneWindow(&state.similarSoundsWindow);
    state.similarSoundsWindow.requestMove = true;
}

void InvalidateSimilarSoundsWindow(AppState& state) {
    if (!state.similarSoundsWorkflow) return;
    state.similarSoundsWorkflow->Invalidate();
    state.similarSoundsSelectedRow = -1;
    state.similarSoundsLocalReference.reset();
}

static void DrawSimilarAnalysisReport(AppState& state) {
    namespace report_layout = HarkenSearch::similar_analysis_report;
    const bool opening = state.showSimilarAnalysisReport;
    if (opening) {
        ImGui::OpenPopup(L(Similar_AnalysisReport));
        state.showSimilarAnalysisReport = false;
    }
    // The work area, not the whole viewport: the dialog must stay clear of the
    // taskbar/dock and of the main window's own chrome.
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const report_layout::Rect workArea{
        mainViewport->WorkPos.x, mainViewport->WorkPos.y,
        mainViewport->WorkSize.x, mainViewport->WorkSize.y};
    const report_layout::Rect storedSize{
        0.0f, 0.0f, state.settings.similarAnalysisReportWidth,
        state.settings.similarAnalysisReportHeight};
    const report_layout::Rect openSize = report_layout::ClampSize(storedSize, workArea);
    // First frame of every open: apply the remembered size. Later frames leave
    // the size alone so a drag of the edge is not overwritten.
    ImGui::SetNextWindowSize(ImVec2(openSize.w, openSize.h),
                             opening ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(report_layout::kMinimumWidth, report_layout::kMinimumHeight),
        ImVec2(FLT_MAX, FLT_MAX));
    // BeginAlertDialog defaults to ImGuiWindowFlags_AlwaysAutoResize, which
    // fits the dialog to its content and makes edge resizing impossible. This
    // one owns its size, so it must opt out and let the remembered size land.
    if (aura::ui::BeginAlertDialog(L(Similar_AnalysisReport), L(Similar_AnalysisReport),
                                  ImGuiWindowFlags_None)) {
        if (state.manualSimilarityTask) state.manualSimilarityResultVisibleFrame = ImGui::GetFrameCount();
        if (opening || ImGui::IsWindowAppearing()) {
            // ImGui recycles the popup window, so a dialog dragged past the
            // main window edge returns mostly off-screen. Only an overflowing
            // dialog moves; a visible one keeps the user's position.
            const ImVec2 position = ImGui::GetWindowPos();
            const ImVec2 size = ImGui::GetWindowSize();
            const report_layout::Rect clamped = report_layout::ClampToWorkArea(
                report_layout::Rect{position.x, position.y, size.x, size.y}, workArea);
            if (clamped.x != position.x || clamped.y != position.y)
                ImGui::SetWindowPos(ImVec2(clamped.x, clamped.y));
        }
        std::lock_guard<std::mutex> lock(state.batchFeatureResultMutex);
        const auto& report = state.batchFeatureResult;
        ImGui::Text(L(Similar_AnalysisSummaryFmt), report.progress.saved, report.progress.skipped, report.progress.failed);
        if (report.cancelled) ImGui::TextWrapped("%s", L(Similar_AnalysisCancelled));
        if (!report.modelError.empty()) ImGui::TextWrapped("%s", L(Similar_AnalysisModelMissing));
        if (!report.error.empty()) ImGui::TextWrapped("%s", L(Similar_AnalysisFailed));
        const ImVec4 secondaryText = SimilarSecondaryText(state);
        if (ImGui::BeginChild("##SimilarAnalysisFailures",
                              ImVec2(0, -report_layout::kFooterStripHeight), false)) {
#if ARIS_PREVIEW_ISOLATION
            // The list owns the remaining height after the summary block, so a
            // cancel/error line shrinks it; report what was actually laid out.
            report_layout::g_qaFailureListHeight = ImGui::GetWindowHeight();
#endif
            const char* reasons[] = {L(Similar_FailureUnreadable), L(Similar_FailureSilent), L(Similar_FailureChanged), L(Similar_FailureModel), L(Similar_FailureSave)};
            // One failure per row: the reason and the file share a line and the
            // path trails it without wrapping, so 44 failures stay readable
            // instead of doubling in height. The full path stays one hover away.
            const float rowHeight = report_layout::FailureRowHeight(
                ImGui::GetTextLineHeight(), ImGui::GetStyle().ItemSpacing.y);
#if ARIS_PREVIEW_ISOLATION
            report_layout::g_qaFailureRowHeight = rowHeight;
#endif
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(report.issues.size()), rowHeight);
            while (clipper.Step()) for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                const auto& issue = report.issues[index];
                ImGui::PushID(index);
                ImGui::Text("%s: %s", reasons[static_cast<int>(issue.reason)], issue.file.name.c_str());
                if (ImGui::IsItemHovered() && !issue.file.path.empty())
                    HarkenSearch::SetTooltip("%s", issue.file.path.c_str());
                if (!issue.file.path.empty()) {
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, secondaryText);
                    ImGui::TextUnformatted(issue.file.path.c_str());
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered()) HarkenSearch::SetTooltip("%s", issue.file.path.c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        if (aura::ui::ActionButton(L(Close), ImVec2(100, 28), aura::ui::ButtonVariant::Quiet)) ImGui::CloseCurrentPopup();
        // Remember whatever the user settled on, including a drag this frame.
        const ImVec2 settled = ImGui::GetWindowSize();
        if (settled.x > 0.0f && settled.y > 0.0f &&
            (std::abs(settled.x - state.settings.similarAnalysisReportWidth) >= 1.0f ||
             std::abs(settled.y - state.settings.similarAnalysisReportHeight) >= 1.0f)) {
            state.settings.similarAnalysisReportWidth = settled.x;
            state.settings.similarAnalysisReportHeight = settled.y;
            state.settingsDirty = true;
            state.settingsDirtyAt = ImGui::GetTime();
        }
        aura::ui::EndAlertDialog();
    }
}

static void DrawSimilarSoundsBody(AppState& state, bool windowFocused, bool independentLayout = false) {
    HarkenSearch::SimilarityWorkflow& workflow = *state.similarSoundsWorkflow;
    HarkenSearch::SimilarityWorkflowSnapshot snapshot = workflow.Snapshot();
    const bool sharedPanelStyle = state.settings.theme != AppTheme::Custom &&
        !state.settings.useCustomColors && !ThemeColors::customized();
    const bool sharedPanelLayout = sharedPanelStyle && !independentLayout;
    const bool compact = similar::NeedsCompactHeader(ImGui::GetContentRegionAvail(),
        ImGui::GetFontSize(), ImGui::GetFrameHeight());
    if (sharedPanelStyle) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemeColors::current().metadataPanelBG);
        ImGui::PushStyleColor(ImGuiCol_Text, ThemeColors::current().metadataPanelText);
    }
    if (sharedPanelLayout) {
        // The host owns the single perimeter. Inset the content inside it,
        // so controls and the scrollable table never sit on that line.
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
            compact ? ImVec2(0.0f, 0.0f) : ImVec2(kContentPadding, kContentPadding));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
            compact ? ImVec2(4.0f, 4.0f) : ImVec2(kItemGap, kItemGap));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    }
    const ImGuiChildFlags childFlags = sharedPanelLayout ? ImGuiChildFlags_AlwaysUseWindowPadding : 0;
    const ImGuiWindowFlags bodyFlags = compact ?
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse : 0;
    if (ImGui::BeginChild("##SimilarContent", ImVec2(0, 0), childFlags, bodyFlags)) {
        if (DrawSimilarSoundsActionRow(state, workflow, snapshot, compact)) {
            snapshot = workflow.Snapshot();
        }

        // A short panel keeps the reference and primary controls in place while
        // results, advanced options, and longer status text scroll below.
        if (!compact || ImGui::BeginChild("##SimilarScrollableContent", ImVec2(0, 0))) {
            const bool indexing = state.batchFeatureExtracting.load();
            const char* status = snapshot.status == HarkenSearch::SimilarityWorkflowStatus::Searching
                ? L(Similar_Searching) : SimilarSoundsBodyMessage(snapshot, indexing);
            if (status) {
                ImGui::PushStyleColor(ImGuiCol_Text, SimilarSecondaryText(state));
                ImGui::TextWrapped("%s", status);
                ImGui::PopStyleColor();
                ThemeInspector::RegisterLastItem("similar.status");
            }
            if (indexing) DrawSimilarityIndexProgress(state);

            if (state.similarSoundsMoreExpanded) {
                // Reserve room for results, with scrolling inside More on short panels.
                const float availableHeight = ImGui::GetContentRegionAvail().y;
                const float minimum = 2.0f * ImGui::GetTextLineHeightWithSpacing();
                const float reserved = std::max(24.0f, static_cast<float>(state.settings.rowHeight)) +
                    3.0f * ImGui::GetFrameHeightWithSpacing();
                const float moreHeight = std::max(minimum, availableHeight - reserved);
                ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, moreHeight));
                if (ImGui::BeginChild("##SimilarMoreContent", ImVec2(0.0f, 0.0f),
                                      ImGuiChildFlags_AutoResizeY)) {
                    DrawSimilarSoundsOptions(state, workflow);
                    DrawSimilarityIndexPanel(state, independentLayout);
                }
                ImGui::EndChild();
            }
            // Starting analysis or changing its inputs can invalidate the results.
            snapshot = workflow.Snapshot();
            if (snapshot.status == HarkenSearch::SimilarityWorkflowStatus::ResultsReady ||
                state.similarSoundsMoreExpanded) {
                if (sharedPanelLayout) {
                    ImVec4 divider = ThemeColors::infoPanelDockEdge(ThemeColors::current());
                    divider.w = 0.32f;
                    ImGui::PushStyleColor(ImGuiCol_Separator, divider);
                    ImGui::Separator();
                    ImGui::PopStyleColor();
                }
                ImGui::TextUnformatted(L(Similar_Results));
                if (state.similarSoundsMoreExpanded) {
                    const auto& theme = ThemeColors::current();
                    const ImVec4 headingSurface = TransportContrast::Over(
                        ImGui::GetStyleColorVec4(ImGuiCol_ChildBg), ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
                    ImGui::PushStyleColor(ImGuiCol_Text, sharedPanelStyle ? SimilarSecondaryText(state) :
                        TransportContrast::ForSurface(theme.resultsSecondaryText, headingSurface, 4.7));
                    ImGui::SameLine();
                    ImGui::Text("%d", static_cast<int>(snapshot.rows.size()));
                    if (snapshot.totalFiles > 0 && snapshot.indexed < snapshot.totalFiles) {
                        ImGui::TextWrapped(L(Similar_CoverageFmt),
                            static_cast<int>(snapshot.indexed), static_cast<int>(snapshot.totalFiles));
                        ThemeInspector::RegisterLastItem("similar.results.coverage");
                    }
                    ImGui::PopStyleColor();
                }
            }
            DrawSimilarSoundsResultsTable(state, snapshot, windowFocused, independentLayout);
            DrawSimilarAnalysisReport(state);
        }
        if (compact) ImGui::EndChild();
    }
    ImGui::EndChild();
    if (sharedPanelLayout) ImGui::PopStyleVar(3);
    if (sharedPanelStyle) ImGui::PopStyleColor(2);
}

static void PollSimilarSoundsWorkflow(AppState& state) {
    auto mainReference = ResolveCurrentSimilarityReference(state);
    const int64_t referenceId = mainReference ? mainReference->fileId : -1;
    if (referenceId != state.similarSoundsObservedSelectionId) {
        state.similarSoundsObservedSelectionId = referenceId;
        state.similarSoundsSelectedRow = -1;
        state.similarSoundsLocalReference.reset();
    }
    auto reference = state.similarSoundsLocalReference ?
        state.similarSoundsLocalReference : std::move(mainReference);
    HarkenSearch::SimilarityWorkflow& workflow = *state.similarSoundsWorkflow;
    workflow.SetDatabasePath(state.database.getMainDbPath());
    workflow.SetReference(std::move(reference));
    const bool batchExtracting = state.batchFeatureExtracting.load();
    if (batchExtracting && !state.similarSoundsObservedBatchExtracting) {
        workflow.Invalidate();
        state.similarSoundsSelectedRow = -1;
    }
    state.similarSoundsObservedBatchExtracting = batchExtracting;
    workflow.Poll();
}

void RenderSimilarSoundsContent(AppState& state, bool independentLayout) {
    if (!state.similarSoundsWorkflow) {
        state.similarSoundsWorkflow =
            std::make_unique<HarkenSearch::SimilarityWorkflow>(
                HarkenSearch::MakeSimilarityQueryV2Handler(GetSimilarityModelDirUtf8()));
    }
    PollSimilarSoundsWorkflow(state);
    DrawSimilarSoundsBody(state, ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows),
        independentLayout);
}

void RenderSimilarSoundsWindow(AppState& state) {
    similar::ResetDisclosureOnClose(state.panelSimilarSounds.visible, state.similarSoundsMoreExpanded);
    if (!state.similarSoundsWorkflow || state.panelSimilarSounds.visible ||
        !state.panelSimilarSounds.floating) {
        return;
    }
    PollSimilarSoundsWorkflow(state);
}

} // namespace aura::ui
