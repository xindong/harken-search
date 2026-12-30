// 结果表的列：旧列布局迁移、右键选列菜单，以及按列排序。
// 函数体从 main.cpp 原样搬来；入口说明见 ResultsTableColumns.h。

#include "ResultsTableColumns.h"

#include "AppState.h"
#include "Database.h"
#include "Localization.h"
#include "UIRenderer.h"
#include "Utils.h"
#include "ui/ResultsPanelLayout.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

// Copy one saved results-table layout into a freshly sized settings block.
// Trailing columns of the new layout start from their defaults (metadata hidden,
// audition heat visible) so an appended column can never inherit a stale slot.
static void CopyResultsColumnSettings(ImGuiTableSettings* saved, ImGuiTableSettings* target,
                                      int savedCoverCount, int coverColumnCount, int totalColumns) {
    target->SaveFlags = saved->SaveFlags;
    target->RefScale = saved->RefScale;
    auto* columns = target->GetColumnSettings();
    for (int index = kResultsLegacyColumnCount + coverColumnCount; index < totalColumns; ++index) {
        columns[index].Index = static_cast<ImGuiTableColumnIdx>(index);
        columns[index].DisplayOrder = static_cast<ImGuiTableColumnIdx>(index);
        columns[index].WidthOrWeight = -1.0f;
        columns[index].IsEnabled = index >= totalColumns - kResultsHeatColumnCount ? 1 : 0;
    }
    for (int index = 0; index < saved->ColumnsCount; ++index) {
        const auto& column = saved->GetColumnSettings()[index];
        if (column.Index < 0 || (savedCoverCount && !coverColumnCount && index == kResultsCoverColumnIndex)) continue;
        const int targetIndex = index < kResultsCoverColumnIndex + savedCoverCount
            ? index : index + coverColumnCount - savedCoverCount;
        if (targetIndex < 0 || targetIndex >= totalColumns) continue;
        columns[targetIndex] = column;
        columns[targetIndex].Index = static_cast<ImGuiTableColumnIdx>(targetIndex);
    }
}

void MigrateResultsColumnSettings(ImGuiID tableId, int totalColumns, int coverColumnCount) {
    ImGuiTableSettings* saved = ImGui::TableSettingsFindByID(tableId);
    if (!saved || saved->ColumnsCount == totalColumns) return;
    const int savedCount = saved->ColumnsCount;
    // Layouts written by this build always carry cover + metadata + heat; the
    // older ones carry fewer trailing columns. Each width has exactly one meaning.
    const int currentBase = kResultsLegacyColumnCount + kResultsTailColumnCount;
    const int legacyBase = kResultsLegacyColumnCount + kResultsNewMetadataColumnCount;
    int savedCoverCount = -1;
    if (savedCount == currentBase || savedCount == currentBase + 1) {
        savedCoverCount = savedCount - currentBase;
    } else if (savedCount == legacyBase || savedCount == legacyBase + 1) {
        savedCoverCount = savedCount - legacyBase;
    } else if (savedCount == kResultsLegacyColumnCount || savedCount == kResultsLegacyColumnCount + 1) {
        savedCoverCount = savedCount - kResultsLegacyColumnCount;
    }
    if (savedCoverCount < 0) return;

    auto& settings = GImGui->SettingsTables;
    const int savedOffset = settings.offset_from_ptr(saved);
    ImGuiTableSettings* migrated = ImGui::TableSettingsCreate(tableId, totalColumns);
    saved = settings.ptr_from_offset(savedOffset);
    CopyResultsColumnSettings(saved, migrated, savedCoverCount, coverColumnCount, totalColumns);
    saved->ID = 0;
}

// One-time import of the pre-heat results layout so an existing library keeps
// every column width, display order and visibility, with only the heat column
// appended at the far right.
void ImportLegacyResultsColumnSettings(ImGuiID tableId, int totalColumns, int coverColumnCount) {
    if (ImGui::TableSettingsFindByID(tableId)) return;
    ImGuiTableSettings* legacy = ImGui::TableSettingsFindByID(
        ImGui::GetID(harken::results::LegacyTableName(false)));
    if (!legacy) return;
    const int savedCount = legacy->ColumnsCount;
    const int savedExtra = savedCount - kResultsLegacyColumnCount;
    if (savedExtra < 0 || savedExtra > kResultsNewMetadataColumnCount + 1) return;
    const int savedCoverCount = savedExtra < kResultsNewMetadataColumnCount
        ? savedExtra : savedExtra - kResultsNewMetadataColumnCount;

    auto& settings = GImGui->SettingsTables;
    const int savedOffset = settings.offset_from_ptr(legacy);
    ImGuiTableSettings* migrated = ImGui::TableSettingsCreate(tableId, totalColumns);
    legacy = settings.ptr_from_offset(savedOffset);
    CopyResultsColumnSettings(legacy, migrated, savedCoverCount, coverColumnCount, totalColumns);
    legacy->ID = 0;
}

void DrawResultsColumnSelector(ImGuiTable* table, int legacyColumnCount) {
    if (!ImGui::TableBeginContextMenuPopup(table)) return;
    ImGui::TableDrawDefaultContextMenu(table, table->Flags & ~ImGuiTableFlags_Hideable);
    ImGui::Separator();
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);

    const auto drawColumn = [table](int index) {
        auto& column = table->Columns[index];
        if (column.Flags & ImGuiTableColumnFlags_Disabled) return;
        const bool canToggle = !(column.Flags & ImGuiTableColumnFlags_NoHide) &&
            (!column.IsUserEnabled || table->ColumnsEnabledCount > 1);
        ImGui::PushID(index);
        if (ImGui::MenuItem(ImGui::TableGetColumnName(table, index), nullptr, column.IsUserEnabled, canToggle))
            column.IsUserEnabledNextFrame = !column.IsUserEnabled;
        ImGui::PopID();
    };
    constexpr SortColumn commonMetadata[] = {
        SortColumn::Description, SortColumn::Keywords, SortColumn::Artist, SortColumn::Album,
        SortColumn::Category, SortColumn::BPM, SortColumn::MusicalKey,
    };
    const auto isAdvanced = [](SortColumn field) {
        switch (field) {
        case SortColumn::Mood:
        case SortColumn::DateAdded:
        case SortColumn::FilePath:
        case SortColumn::Loudness:
        case SortColumn::RMS:
        case SortColumn::TruePeak:
        case SortColumn::Rating:
            return true;
        default:
            return false;
        }
    };
    for (const auto field : commonMetadata) {
        for (int index = 0; index < legacyColumnCount; ++index) {
            if (table->Columns[index].UserID == static_cast<ImGuiID>(field)) {
                drawColumn(index);
                break;
            }
        }
    }
    ImGui::Separator();
    for (int index = 0; index < legacyColumnCount; ++index) {
        const auto field = static_cast<SortColumn>(table->Columns[index].UserID);
        if (!isAdvanced(field) && std::find(std::begin(commonMetadata), std::end(commonMetadata), field) == std::end(commonMetadata))
            drawColumn(index);
    }
    if (ImGui::BeginMenu(L(Col_Advanced))) {
        for (int index = legacyColumnCount; index < table->ColumnsCount; ++index) drawColumn(index);
        for (int index = 0; index < legacyColumnCount; ++index) {
            if (isAdvanced(static_cast<SortColumn>(table->Columns[index].UserID))) drawColumn(index);
        }
        ImGui::EndMenu();
    }
    ImGui::PopItemFlag();
    ImGui::EndPopup();
}

// Sort search results
void SortResults(std::vector<AudioRecord>& results, SortColumn column, bool ascending) {
    std::sort(results.begin(), results.end(), [column, ascending](const AudioRecord& a, const AudioRecord& b) {
        int cmp = 0;
        switch (column) {
            case SortColumn::FileName:
                cmp = CompareNaturalUtf8(a.fileName, b.fileName);
                break;
            case SortColumn::Duration:
                cmp = (a.durationSeconds < b.durationSeconds) ? -1 : (a.durationSeconds > b.durationSeconds) ? 1 : 0;
                break;
            case SortColumn::Format:
                cmp = a.format.compare(b.format);
                break;
            case SortColumn::Size:
                cmp = (a.fileSize < b.fileSize) ? -1 : (a.fileSize > b.fileSize) ? 1 : 0;
                break;
            case SortColumn::SampleRate:
                cmp = (a.sampleRate < b.sampleRate) ? -1 : (a.sampleRate > b.sampleRate) ? 1 : 0;
                break;
            case SortColumn::Description:
                cmp = a.description.compare(b.description);
                break;
            case SortColumn::Keywords:
                cmp = a.keywords.compare(b.keywords);
                break;
            case SortColumn::Channels:
                cmp = (a.channels < b.channels) ? -1 : (a.channels > b.channels) ? 1 : 0;
                break;
            case SortColumn::Category:
                cmp = a.category.compare(b.category);
                break;
            case SortColumn::Artist:
                cmp = a.artist.compare(b.artist);
                break;
            case SortColumn::Album:
                cmp = a.album.compare(b.album);
                break;
            case SortColumn::BPM: {
                auto parseBpm = [](const std::string& s) {
                    if (s.empty()) return -1.0;
                    try { return std::stod(s); } catch (...) { return -1.0; }
                };
                double bpmA = parseBpm(a.getMeta("bpm"));
                double bpmB = parseBpm(b.getMeta("bpm"));
                cmp = (bpmA < bpmB) ? -1 : (bpmA > bpmB) ? 1 : 0;
                break;
            }
            case SortColumn::MusicalKey:
                cmp = a.getMeta("musical_key").compare(b.getMeta("musical_key"));
                break;
            case SortColumn::Mood:
                cmp = a.getMeta("mood").compare(b.getMeta("mood"));
                break;
            case SortColumn::DateAdded:
                cmp = (a.dateAdded < b.dateAdded) ? -1 : (a.dateAdded > b.dateAdded) ? 1 : 0;
                break;
            case SortColumn::FilePath:
                cmp = a.filePath.compare(b.filePath);
                break;
            case SortColumn::Rating:
                cmp = (a.rating < b.rating) ? -1 : (a.rating > b.rating) ? 1 : 0;
                break;
            case SortColumn::Cover: {
                // 封面排序逻辑：有封面优先，然后同封面 key 聚合
                std::string keyA = a.embeddedCoverKey.empty() ? a.folderCoverKey : a.embeddedCoverKey;
                std::string keyB = b.embeddedCoverKey.empty() ? b.folderCoverKey : b.embeddedCoverKey;
                bool hasA = !keyA.empty();
                bool hasB = !keyB.empty();
                if (hasA != hasB) {
                    cmp = hasA ? -1 : 1;
                } else if (hasA && hasB) {
                    cmp = keyA.compare(keyB);
                    if (cmp == 0) cmp = CompareNaturalUtf8(a.fileName, b.fileName);
                } else {
                    cmp = CompareNaturalUtf8(a.fileName, b.fileName);
                }
                break;
            }
            case SortColumn::Loudness:
            case SortColumn::RMS:
            case SortColumn::TruePeak: {
                extern AppState* g_appState;
                auto& cache = g_appState->waveformCache;
                auto itA = cache.find(a.filePath);
                auto itB = cache.find(b.filePath);
                float valA = -999.0f, valB = -999.0f;
                if (column == SortColumn::Loudness) {
                    if (itA != cache.end() && itA->second.hasLoudnessData) valA = itA->second.integratedLUFS;
                    if (itB != cache.end() && itB->second.hasLoudnessData) valB = itB->second.integratedLUFS;
                } else if (column == SortColumn::RMS) {
                    if (itA != cache.end() && itA->second.hasTrueRms) valA = itA->second.trueRmsDbfs;
                    if (itB != cache.end() && itB->second.hasTrueRms) valB = itB->second.trueRmsDbfs;
                } else {
                    if (itA != cache.end() && itA->second.hasLoudnessData) valA = itA->second.truePeakDBTP;
                    if (itB != cache.end() && itB->second.hasLoudnessData) valB = itB->second.truePeakDBTP;
                }
                cmp = (valA < valB) ? -1 : (valA > valB) ? 1 : 0;
                break;
            }
        }
        return ascending ? (cmp < 0) : (cmp > 0);
    });
}
