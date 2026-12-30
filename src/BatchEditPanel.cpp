// 批量编辑面板：批量改文件名，按规则批量改标题、描述、关键词、分类。
// 函数体从 main.cpp 原样搬来；入口说明见 BatchEditPanel.h。

#include "BatchEditPanel.h"

#include "AppState.h"
#include "BatchMetadataRuleEdit.h"
#include "BatchMetadataRuleEditUi.h"
#include "BatchRenameExecutionWorkflow.h"
#include "BatchRenamePolicy.h"
#include "Database.h"
#include "HarkenSearchDesignTokens.generated.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "MainPathText.h"
#include "Theme.h"
#include "TooltipHoverDelay.h"
#include "TransientScrollbarHost.h"
#include "UIRenderer.h"
#include "UndoSystem.h"
#include "WindowsMain.h"
#include "ui/ActionButtonStyle.h"
#include "ui/UiScale.h"
#include "../thirdparty/lucide/IconsLucide.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Batch Rename Helper Functions

static const char* GetRenameModeName(AppState::RenameMode mode) {
    switch (mode) {
        case AppState::RenameMode::TextReplace: return L(RenMode_Replace);
        case AppState::RenameMode::RegexReplace: return L(RenMode_Regex);
        case AppState::RenameMode::DeleteText: return L(RenMode_DeleteText);
        case AppState::RenameMode::AddPrefix: return L(RenMode_AddPrefix);
        case AppState::RenameMode::AddSuffix: return L(RenMode_AddSuffix);
        case AppState::RenameMode::DeleteStartChars: return L(RenMode_DeleteFrontN);
        case AppState::RenameMode::DeleteEndChars: return L(RenMode_DeleteEndN);
        case AppState::RenameMode::DeleteChinese: return L(RenMode_DeleteChinese);
        case AppState::RenameMode::DeleteEnglish: return L(RenMode_DeleteEnglish);
        case AppState::RenameMode::DeleteNumbers: return L(RenMode_DeleteDigits);
        case AppState::RenameMode::DeletePunctuation: return L(RenMode_DeletePunct);
        case AppState::RenameMode::UpperToTitle: return L(RenMode_CapToTitle);
        case AppState::RenameMode::TraditionalToSimplified: return L(RenMode_TradToSimp);
        case AppState::RenameMode::RemoveExtraBrackets: return L(RenMode_DeleteBrackets);
        case AppState::RenameMode::ExtractBracketContent: return L(RenMode_ExtractBrackets);
        case AppState::RenameMode::InsertSequenceNumber: return L(RenMode_InsertSeq);
        case AppState::RenameMode::ToLowercase: return L(RenMode_ToLower);
        case AppState::RenameMode::ToUppercase: return L(RenMode_ToUpper);
        case AppState::RenameMode::ReplaceSpaces: return L(RenMode_ReplaceSpaces);
        case AppState::RenameMode::TrimSpaces: return L(RenMode_TrimSpaces);
        case AppState::RenameMode::DeleteFromMatchedTextToEnd: return L(RenMode_DeleteFromMatched);
        default: return L(RenMode_Unknown);
    }
}

static const char* GetRenameModeDescription(AppState::RenameMode mode) {
    switch (mode) {
        case AppState::RenameMode::TextReplace: return L(RenDesc_Replace);
        case AppState::RenameMode::RegexReplace: return L(RenDesc_Regex);
        case AppState::RenameMode::DeleteText: return L(RenDesc_DeleteText);
        case AppState::RenameMode::AddPrefix: return L(RenDesc_AddPrefix);
        case AppState::RenameMode::AddSuffix: return L(RenDesc_AddSuffix);
        case AppState::RenameMode::DeleteStartChars: return L(RenDesc_DeleteFrontN);
        case AppState::RenameMode::DeleteEndChars: return L(RenDesc_DeleteEndN);
        case AppState::RenameMode::DeleteChinese: return L(RenDesc_DeleteChinese);
        case AppState::RenameMode::DeleteEnglish: return L(RenDesc_DeleteEnglish);
        case AppState::RenameMode::DeleteNumbers: return L(RenDesc_DeleteDigits);
        case AppState::RenameMode::DeletePunctuation: return L(RenDesc_DeletePunct);
        case AppState::RenameMode::UpperToTitle: return L(RenDesc_CapToTitle);
        case AppState::RenameMode::TraditionalToSimplified: return L(RenDesc_TradToSimp);
        case AppState::RenameMode::RemoveExtraBrackets: return L(RenDesc_DeleteBrackets);
        case AppState::RenameMode::ExtractBracketContent: return L(RenDesc_ExtractBrackets);
        case AppState::RenameMode::InsertSequenceNumber: return L(RenDesc_InsertSeq);
        case AppState::RenameMode::ToLowercase: return L(RenDesc_ToLower);
        case AppState::RenameMode::ToUppercase: return L(RenDesc_ToUpper);
        case AppState::RenameMode::ReplaceSpaces: return L(RenDesc_ReplaceSpaces);
        case AppState::RenameMode::TrimSpaces: return L(RenDesc_TrimSpaces);
        case AppState::RenameMode::DeleteFromMatchedTextToEnd: return L(RenMode_DeleteFromMatchedDesc);
        default: return "";
    }
}


// Generate rename preview for selected files
static void GenerateBatchRenamePreview(AppState& state, const std::vector<AudioRecord>& selectedRecords) {
    std::vector<aura::rename::PreviewInput> inputs;
    inputs.reserve(selectedRecords.size());
    for (const auto& record : selectedRecords) {
        inputs.push_back({record.fileName, record.filePath, record.id});
    }

    const aura::rename::PreviewLabels labels{
        L(RenStatus_NoRules),
        L(RenStatus_NoChange),
        L(RenStatus_EmptyName),
        L(RenStatus_Duplicate),
        L(RenStatus_Exists),
        u8"OK",
        L(RenStatus_Suffix),
    };
    state.renamePreviewList =
        aura::rename::BuildPreview(inputs, state.renameRuleQueue, labels);
    state.renamePreviewDbPath = state.currentDbPathUtf8;
}

// Execute batch rename
// Unified batch edit (REQ-20261126-UNIFIED-BATCH-EDIT).
// One target column per batch: each row starts from its stored value, the
// ordered rules transform it, and only the confirmed preview is written.

static aura::metadata::RuleEditColumn BatchRuleEditColumnOf(const AppState& state) {
    switch (state.batchEditTarget) {
    case 1: return aura::metadata::RuleEditColumn::Title;
    case 2: return aura::metadata::RuleEditColumn::Description;
    case 3: return aura::metadata::RuleEditColumn::Keywords;
    case 4: return aura::metadata::RuleEditColumn::Category;
    default: return aura::metadata::RuleEditColumn::FileName;
    }
}

static bool UsesKeywordRuleModes(const AppState& state) {
#if defined(__APPLE__)
    return BatchRuleEditColumnOf(state) == aura::metadata::RuleEditColumn::Keywords;
#else
    (void)state;
    return false;
#endif
}

static std::vector<aura::metadata::RuleEditRecord> CollectRuleEditRecords(
    const std::vector<AudioRecord>& selectedRecords) {
    std::vector<aura::metadata::RuleEditRecord> records;
    records.reserve(selectedRecords.size());
    for (const auto& record : selectedRecords) {
        aura::metadata::RuleEditRecord row;
        row.id = record.id;
        row.fileName = PathToUtf8Main(Utf8ToPathMain(record.filePath).filename());
        row.title = record.title;
        row.description = record.description;
        row.keywords = record.keywords;
        row.category = record.category;
        records.push_back(std::move(row));
    }
    return records;
}

static void InvalidateBatchMetadataPreview(AppState& state, bool stale);

static bool ValidateBatchMetadataPreview(AppState& state) {
    const auto& preview = state.batchRuleEditPreview;
    if (preview.rows.empty()) return false;
    const auto column = BatchRuleEditColumnOf(state);
    if (preview.column != column ||
        state.batchRuleEditPreviewDbPath != state.currentDbPathUtf8 ||
        state.batchRuleEditPreviewAllSelected != state.allSelected ||
        (!state.allSelected && state.batchRuleEditPreviewSelection != state.selectedIndicesSet)) {
        InvalidateBatchMetadataPreview(state, true);
        return false;
    }
    const auto resultsGeneration = state.searchResultsGen_;
    const auto dataRevision = state.database.dataRevision();
    if (state.batchRuleEditPreviewResultsGeneration == resultsGeneration &&
        state.batchRuleEditPreviewDataRevision == dataRevision) {
        return true;
    }
    const auto records = CollectRuleEditRecords(state.getSelectedRecords());
    if (preview.signature != aura::metadata::BuildRuleEditSignature(column, records, state.batchRuleEditRules)) {
        InvalidateBatchMetadataPreview(state, true);
        return false;
    }
    state.batchRuleEditPreviewResultsGeneration = resultsGeneration;
    state.batchRuleEditPreviewDataRevision = dataRevision;
    return true;
}

namespace aura::ui {

void RefreshBatchRuleEditPreview(AppState& state) {
    state.batchRuleEditPreview = aura::metadata::BuildRuleEditPreview(
        BatchRuleEditColumnOf(state), CollectRuleEditRecords(state.getSelectedRecords()),
        state.batchRuleEditRules);
    state.batchRuleEditPreviewDbPath = state.currentDbPathUtf8;
    state.batchRuleEditPreviewAllSelected = state.allSelected;
    state.batchRuleEditPreviewSelection.clear();
    if (!state.allSelected) state.batchRuleEditPreviewSelection = state.selectedIndicesSet;
    state.batchRuleEditPreviewResultsGeneration = state.searchResultsGen_;
    state.batchRuleEditPreviewDataRevision = state.database.dataRevision();
    state.batchRuleEditStale = false;
    state.batchRuleEditMessage.clear();
    state.batchRuleEditFailed = false;
}

bool ApplyBatchRuleEdit(AppState& state) {
    auto& preview = state.batchRuleEditPreview;
    if (!ValidateBatchMetadataPreview(state) || !preview.CanApply()) return false;

    const std::string column = aura::metadata::RuleEditColumnName(preview.column);
    std::vector<std::pair<int64_t, MetadataEditPatch>> items;
    std::unordered_map<int64_t, std::string> expected;
    auto undoOp = std::make_shared<MetadataPatchOp>();
    undoOp->editKind = MetadataUndoKind::BatchEdit;
    undoOp->targetColumn = column;
    items.reserve(preview.rows.size());
    undoOp->entries.reserve(preview.rows.size());
    for (const auto& row : preview.rows) {
        if (!row.error.empty() || row.blockedEmpty || !row.changed) continue;
        MetadataEditPatch patch;
        patch.set(column, row.newValue);
        items.push_back({row.id, std::move(patch)});
        expected[row.id] = row.oldValue;
        undoOp->entries.push_back({row.id, {{column, row.oldValue}}, {{column, row.newValue}}});
    }
    if (items.empty()) {
        state.batchRuleEditMessage = L(Batch_RuleEditNoChanges);
        state.batchRuleEditFailed = true;
        state.batchRuleEditPreview = {};
        return false;
    }

    BatchMetadataApplyResult result;
    auto* appState = &state;
    auto undoHold = undoOp;
    const auto finish = [appState, undoHold](const BatchMetadataApplyResult& res) {
        if (res.failed == 0 && res.success > 0) {
            appState->undoStack.push(
                std::unique_ptr<UndoOperation>(new MetadataPatchOp(std::move(*undoHold))));
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), L(Batch_RuleEditAppliedFmt), res.success);
            appState->batchRuleEditMessage = buffer;
            appState->batchRuleEditFailed = false;
            appState->batchRuleEditPreview = {};
            appState->batchRuleEditStale = false;
            RefreshSearchResults(*appState, false);
            return;
        }
        const std::string reason =
            res.errors.empty() ? std::string(L(Batch_RuleEditStale)) : res.errors.front();
        char buffer[512];
        std::snprintf(buffer, sizeof(buffer), L(Batch_RuleEditFailedFmt), reason.c_str());
        appState->batchRuleEditMessage = buffer;
        appState->batchRuleEditFailed = true;
        appState->batchRuleEditPreview = {};
        appState->batchRuleEditStale = true;
    };
    // 按规则批量改也是批量改元数据：写入走同一套后台会话，浮层因此能看到进度。
    if (state.StartMetadataBatch(
            [appState, items = std::move(items), column, expected = std::move(expected)]
            (AppState::MetadataBatchSink& sink, std::atomic<bool>* cancelFlag) {
                return appState->database.applyMetadataPatchManyGuarded(
                    items, column, expected,
                    [&sink](const MetadataPatchProgress& progress) {
                        sink(progress.done, progress.total, progress.verifying);
                    },
                    cancelFlag);
            },
            [finish](const BatchMetadataApplyResult& res, bool crashed) {
                if (crashed) {
                    BatchMetadataApplyResult failed = res;
                    failed.errors.push_back("cancelled by failure");
                    finish(failed);
                    return;
                }
                finish(res);
            })) {
        return true;
    }
    state.batchRuleEditMessage = L(Task_MetadataBusy);
    state.batchRuleEditFailed = true;
    return false;
}

} // namespace aura::ui

struct BatchEditPaneLayout {
    float rulesWidth;
    float rulesHeight;
    float previewHeight;
    bool stacked;
};

static BatchEditPaneLayout ResolveBatchEditPaneLayout() {
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const float scale = aura::ui::dpi::UiScale();
    const float frameRow = ImGui::GetFrameHeightWithSpacing();
    const float footer = frameRow + 2.0f * ImGui::GetStyle().ItemSpacing.y + 1.0f;
    const bool stacked = available.x < 430.0f * scale;
    const float rulesWidth = stacked ? 0.0f
        : std::clamp(available.x * 0.38f, 228.0f * scale, 440.0f * scale);
    const float bodyHeight = std::max(available.y - footer, 12.0f * frameRow);
    return {rulesWidth, stacked ? 18.0f * frameRow : bodyHeight,
            stacked ? 12.0f * frameRow : bodyHeight, stacked};
}

static float BatchEditQueueHeight(float footerHeight = 0.0f) {
    const float footer = footerHeight > 0.0f ? footerHeight + ImGui::GetStyle().ItemSpacing.y : 0.0f;
    return std::max(5.0f * ImGui::GetTextLineHeightWithSpacing(),
        ImGui::GetContentRegionAvail().y - footer);
}

static void DrawBatchEditRuleHint(const char* hint) {
    if (hint) {
        ImGui::TextDisabled(L(Main_CheckedItemFmt), hint);
    } else {
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
    }
    ImGui::Spacing();
}

static void InvalidateBatchMetadataPreview(AppState& state, bool stale = false) {
    state.batchRuleEditPreview = {};
    state.batchRuleEditStale = stale;
    state.batchRuleEditMessage.clear();
}

static void DrawBatchMetadataRuleForm(AppState& state) {
    using Mode = aura::metadata::RuleEditMode;
    const char* modes[] = {L(RenMode_Replace), L(RenMode_AddPrefix), L(RenMode_AddSuffix),
                           L(Batch_RuleModeSetFixed), L(Batch_RuleModeAppendBefore),
                           L(Batch_RuleModeAppendAfter), L(Batch_RuleKeywordField)};
    const bool keywordTarget = UsesKeywordRuleModes(state);
    const int wholeFieldIndex = IM_ARRAYSIZE(modes) - 1;
    if (keywordTarget) {
        modes[0] = L(Batch_RuleKeywordTerm);
    } else if (state.batchRuleEditModeIndex == wholeFieldIndex) {
        state.batchRuleEditModeIndex = 0;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##RuleEditMode", &state.batchRuleEditModeIndex, modes,
                 keywordTarget ? IM_ARRAYSIZE(modes) : wholeFieldIndex);

    const int index = state.batchRuleEditModeIndex;
    const auto mode = index == wholeFieldIndex ? Mode::ReplaceKeywordField
        : keywordTarget && index == 0 ? Mode::ReplaceKeywordTerm : static_cast<Mode>(index);
    const bool replace = mode == Mode::Replace || mode == Mode::ReplaceKeywordTerm || mode == Mode::ReplaceKeywordField;
    const char* hint = mode == Mode::Replace ? GetRenameModeDescription(AppState::RenameMode::TextReplace)
        : mode == Mode::AddPrefix ? GetRenameModeDescription(AppState::RenameMode::AddPrefix)
        : mode == Mode::AddSuffix ? GetRenameModeDescription(AppState::RenameMode::AddSuffix)
        : nullptr;
    DrawBatchEditRuleHint(hint);

    if (mode != Mode::SetFixed) {
        const char* valueLabel = replace ? L(RenField_Search)
            : mode == Mode::AddPrefix ? L(RenField_Prefix)
            : mode == Mode::AddSuffix ? L(RenField_Suffix)
            : L(Batch_RuleEditValue);
        ImGui::TextUnformatted(valueLabel);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##RuleEditSearch", state.batchRuleEditSearch, sizeof(state.batchRuleEditSearch));
    }
    if (replace || mode == Mode::SetFixed) {
        ImGui::TextUnformatted(replace ? L(RenField_ReplaceWith) : L(Batch_RuleEditFixedValue));
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##RuleEditReplace", state.batchRuleEditReplace, sizeof(state.batchRuleEditReplace));
    }
    if (mode == Mode::AppendBefore || mode == Mode::AppendAfter) {
        ImGui::TextUnformatted(L(Batch_RuleEditSeparator));
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##RuleEditSeparator", state.batchRuleEditSeparator, sizeof(state.batchRuleEditSeparator));
    }

    ImGui::Spacing();
    if (aura::ui::ActionButton(L(Batch_AddToQueue), ImVec2(150.0f, 0.0f))) {
        state.batchRuleEditRules.push_back({mode, state.batchRuleEditSearch, state.batchRuleEditReplace,
                                           state.batchRuleEditSeparator});
        std::memset(state.batchRuleEditSearch, 0, sizeof(state.batchRuleEditSearch));
        std::memset(state.batchRuleEditReplace, 0, sizeof(state.batchRuleEditReplace));
        std::memset(state.batchRuleEditSeparator, 0, sizeof(state.batchRuleEditSeparator));
        InvalidateBatchMetadataPreview(state);
    }
}

static std::string DescribeBatchEditRule(const aura::metadata::RuleEditRule& rule, bool keywordTarget) {
    using Mode = aura::metadata::RuleEditMode;
    switch (rule.mode) {
        case Mode::Replace:
        case Mode::ReplaceKeywordTerm:
        case Mode::ReplaceKeywordField:
            return std::string(!keywordTarget ? L(RenMode_Replace)
                : rule.mode == Mode::ReplaceKeywordField ? L(Batch_RuleKeywordField) : L(Batch_RuleKeywordTerm))
                + ": '" + rule.value + "' -> '" + rule.replacement + "'";
        case Mode::AddPrefix:
            return std::string(L(RenMode_AddPrefix)) + ": '" + rule.value + "'";
        case Mode::AddSuffix:
            return std::string(L(RenMode_AddSuffix)) + ": '" + rule.value + "'";
        case Mode::SetFixed:
            return std::string(L(Batch_RuleModeSetFixed)) + ": '" + rule.replacement + "'";
        case Mode::AppendBefore:
            return std::string(L(Batch_RuleModeAppendBefore)) + ": '" + rule.value + rule.separator + "'";
        case Mode::AppendAfter:
            return std::string(L(Batch_RuleModeAppendAfter)) + ": '" + rule.separator + rule.value + "'";
    }
    return L(Batch_RuleEditUnsupportedRule);
}

#ifdef __APPLE__
static void DrawInkCenteredGlyph(ImDrawList* draw, const char* glyphUtf8,
                                const ImVec2& rectMin, const ImVec2& rectMax,
                                ImU32 color, float boxHeight) {
    const float centerX = (rectMin.x + rectMax.x) * 0.5f;
    const float centerY = (rectMin.y + rectMax.y) * 0.5f;
    const float pixelScale = ImMax(1.0f, ImGui::GetIO().DisplayFramebufferScale.y);
    const float viewportY = ImGui::GetWindowViewport()->Pos.y;
    const auto snapY = [pixelScale, viewportY](float position) {
        return viewportY + ImFloor((position - viewportY) * pixelScale + 0.5f) / pixelScale;
    };
    const float top = snapY(centerY - boxHeight * 0.5f);
    const float bottom = snapY(centerY + boxHeight * 0.5f);
    const float stroke = boxHeight * 0.15f;
    const float halfStroke = stroke * 0.5f;

    if (std::strcmp(glyphUtf8, ICON_LC_TRASH) == 0) {
        const float halfWidth = boxHeight * 0.35f;
        const float lid = top + stroke * 1.5f;
        draw->AddRectFilled(ImVec2(centerX - stroke, top),
                            ImVec2(centerX + stroke, lid), color);
        draw->AddRectFilled(ImVec2(centerX - halfWidth - halfStroke, lid),
                            ImVec2(centerX + halfWidth + halfStroke, lid + stroke), color);
        draw->AddRectFilled(ImVec2(centerX - halfWidth, lid + stroke),
                            ImVec2(centerX - halfWidth + stroke, bottom - stroke), color);
        draw->AddRectFilled(ImVec2(centerX + halfWidth - stroke, lid + stroke),
                            ImVec2(centerX + halfWidth, bottom - stroke), color);
        draw->AddRectFilled(ImVec2(centerX - halfWidth, bottom - stroke),
                            ImVec2(centerX + halfWidth, bottom), color);
        return;
    }

    draw->AddRectFilled(ImVec2(centerX - halfStroke, top),
                        ImVec2(centerX + halfStroke, bottom), color);
    const bool down = std::strcmp(glyphUtf8, ICON_LC_ARROW_DOWN) == 0;
    const float tip = down ? bottom : top;
    const float direction = down ? -1.0f : 1.0f;
    const float wing = boxHeight * 0.36f;
    const float run = boxHeight * 0.33f;
    const ImDrawListFlags savedFlags = draw->Flags;
    draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (const float side : {-1.0f, 1.0f}) {
        const float innerX = centerX + side * halfStroke;
        draw->AddQuadFilled(ImVec2(innerX, tip),
                            ImVec2(centerX + side * wing, tip + direction * run),
                            ImVec2(centerX + side * (wing - halfStroke),
                                   tip + direction * (run + halfStroke)),
                            ImVec2(innerX, tip + direction * stroke), color);
    }
    draw->Flags = savedFlags;
}
#else
// Queue action icons must read as one set: the Lucide glyphs have different ink
// boxes (the trash is taller than the arrows), so text-line centring leaves them
// visibly off. Draw each glyph from the font atlas scaled to one ink height and
// centred on its button, so the three share one size and one line in every state
// (this is the same helper the batch editor used before it was merged upstream).
static unsigned int BatchIconCodepoint(const char* utf8) {
    if (!utf8 || !*utf8) return 0;
    const unsigned char c0 = static_cast<unsigned char>(utf8[0]);
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0) return ((c0 & 0x1Fu) << 6) | (utf8[1] & 0x3Fu);
    if ((c0 & 0xF0) == 0xE0) {
        return ((c0 & 0x0Fu) << 12) | ((utf8[1] & 0x3Fu) << 6) | (utf8[2] & 0x3Fu);
    }
    if ((c0 & 0xF8) == 0xF0) {
        return ((c0 & 0x07u) << 18) | ((utf8[1] & 0x3Fu) << 12) |
               ((utf8[2] & 0x3Fu) << 6) | (utf8[3] & 0x3Fu);
    }
    return 0;
}

static void DrawInkCenteredGlyph(ImDrawList* draw, const char* glyphUtf8,
                                const ImVec2& rectMin, const ImVec2& rectMax,
                                ImU32 color, float boxHeight) {
    if (!draw || !glyphUtf8 || !*glyphUtf8) return;
    ImFontBaked* baked = ImGui::GetFontBaked();
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (!baked || !atlas) return;
    const ImWchar codepoint = static_cast<ImWchar>(BatchIconCodepoint(glyphUtf8));
    const ImFontGlyph* glyph = baked->FindGlyph(codepoint);
    if (!glyph || !glyph->Visible) return;
    const float quadWidth = glyph->X1 - glyph->X0;
    const float quadHeight = glyph->Y1 - glyph->Y0;
    if (quadWidth <= 0.0f || quadHeight <= 0.0f) return;
    // The atlas quad carries padding, and each Lucide icon fills it differently
    // (arrow-up 0.78, trash-2 1.03 measured on this font). Scaling by that ratio
    // gives every icon the same ink height on the same centre line.
    static constexpr float kArrowInkRatio = 0.78f;
    static constexpr float kTrashInkRatio = 1.03f;
    const float inkRatio = (codepoint == BatchIconCodepoint(ICON_LC_TRASH))
        ? kTrashInkRatio : kArrowInkRatio;
    const float scale = (boxHeight / inkRatio) / quadHeight;
    const float halfW = quadWidth * scale * 0.5f;
    const float halfH = quadHeight * scale * 0.5f;
    // The arrows sit 1px above the quad centre on this font (measured at the
    // queue's 11.6px ink); the trash is already centred.
    const float opticalNudge = (codepoint == BatchIconCodepoint(ICON_LC_TRASH))
        ? 0.0f : (boxHeight / 11.6f);
    const ImVec2 center((rectMin.x + rectMax.x) * 0.5f,
                        (rectMin.y + rectMax.y) * 0.5f + opticalNudge);
    draw->AddImage(atlas->TexRef, ImVec2(center.x - halfW, center.y - halfH),
                   ImVec2(center.x + halfW, center.y + halfH),
                   ImVec2(glyph->U0, glyph->V0), ImVec2(glyph->U1, glyph->V1), color);
}
#endif

// Icon button for the rule queue: the shared secondary frame, with the glyph
// drawn ink-centred so the arrows and the trash share one optical centre.
static bool BatchQueueIconButton(const char* id, const char* glyph, const char* tooltip,
                                 bool enabled) {
    using namespace aura::ui;
    const ActionButtonStyle::Palette palette = ActionButtonStyle::Make(
        ThemeColors::current(), ActionButtonStyle::CurrentSurface(),
        ButtonVariant::Secondary);
    // Scale the design token with the same composed multiplier the rest of the UI
    // uses, so the button and its glyph grow with DPI / interface scale instead of
    // staying a 20px target at 150%.
    const float side = aris::design::kControlHeightSm * aura::ui::dpi::UiScale();
    ImGuiContext& navigation = *ImGui::GetCurrentContext();
    ImGuiIO& io = navigation.IO;
    const ImGuiConfigFlags savedConfig = io.ConfigFlags;
    const bool nativeKeyboardNavigation = (savedConfig & ImGuiConfigFlags_NavEnableKeyboard) != 0;
    const bool queueTabbing = !nativeKeyboardNavigation &&
        navigation.NavMoveScoringItems && (navigation.NavMoveFlags & ImGuiNavMoveFlags_IsTabbing) &&
        navigation.NavWindow == ImGui::GetCurrentWindow();
    const ImGuiID buttonId = ImGui::GetID(id);
    if (queueTabbing && navigation.NavId == buttonId) {
        if (navigation.NavTabbingDir >= 0) {
            navigation.NavTabbingDir = 1;
            if (!enabled) navigation.NavTabbingCounter = 1;
        } else if (!enabled && navigation.NavMoveResultLocal.ID != 0) {
            navigation.NavMoveScoringItems = false;
        }
    }

    bool clicked = false;
    if (!enabled) ImGui::BeginDisabled();
    {
        ActionButtonStyle::Scope scope(palette);
        if (queueTabbing) io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        clicked = ImGui::Button(id, ImVec2(side, side));
        io.ConfigFlags = savedConfig;
    }
    if (enabled || nativeKeyboardNavigation) DrawFocusRing();
    if (enabled && !clicked && !nativeKeyboardNavigation && focus::IsKeyboardInputActive() &&
        ImGui::IsItemFocused() && ImGui::IsWindowFocused() && !ImGui::IsAnyItemActive() &&
        navigation.NavJustMovedToId != buttonId && !io.KeyMods) {
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space}) {
            if (ImGui::IsKeyPressed(key, ImGuiInputFlags_None, ImGuiKeyOwner_NoOwner)) {
                ImGui::SetKeyOwner(key, buttonId, ImGuiInputFlags_LockUntilRelease);
                clicked = true;
                break;
            }
        }
    }
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    DrawInkCenteredGlyph(ImGui::GetWindowDrawList(), glyph, min, max,
                         ImGui::GetColorU32(palette.text), side * 0.58f);
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    if (!enabled) ImGui::EndDisabled();
    if (hovered && tooltip && *tooltip) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

template <typename Rule, typename DrawLabel>
static bool DrawBatchEditQueue(std::vector<Rule>& rules, int& selection, DrawLabel drawLabel) {
    const int count = static_cast<int>(rules.size());
    if (selection >= count) selection = -1;

    ImGui::Separator();
    ImGui::Text(L(Main_ActionQueueFmt), count);
    ImGuiChildFlags queueChildFlags = ImGuiChildFlags_Borders;
#ifdef __APPLE__
    queueChildFlags |= ImGuiChildFlags_NavFlattened;
#endif
    BeginTransientScrollbarChild("##BatchEditQueue",
        ImVec2(0.0f, BatchEditQueueHeight(ImGui::GetFrameHeightWithSpacing())), queueChildFlags);
    bool changed = false;
    for (int index = 0; index < count; ++index) {
        ImGui::PushID(index);
        const auto description = drawLabel(rules[index], changed);
        if (ImGui::Selectable(description.c_str(), index == selection)) selection = index;
        if (ImGui::IsItemHovered()) HarkenSearch::SetTooltip("%s", description.c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();

    // Reorder/remove are icon buttons in a fixed row under the list: their place
    // never depends on which row is selected. 清空 stays a text action because it
    // clears the whole queue rather than acting on the selection.
    if (BatchQueueIconButton("##BatchQueueUp", ICON_LC_ARROW_UP, L(Main_MoveUpBtn),
                             selection > 0)) {
        std::swap(rules[selection], rules[selection - 1]);
        --selection;
        changed = true;
    }
    ImGui::SameLine();
    if (BatchQueueIconButton("##BatchQueueDown", ICON_LC_ARROW_DOWN, L(Main_MoveDownBtn),
                             selection >= 0 && selection + 1 < count)) {
        std::swap(rules[selection], rules[selection + 1]);
        ++selection;
        changed = true;
    }
    ImGui::SameLine();
    if (BatchQueueIconButton("##BatchQueueRemove", ICON_LC_TRASH, L(Main_RemoveBtn2),
                             selection >= 0)) {
        rules.erase(rules.begin() + selection);
        selection = rules.empty() ? -1 : std::min(selection, static_cast<int>(rules.size()) - 1);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(rules.empty());
    if (aura::ui::ActionButton(L(Main_ClearQueueBtn), ImVec2(0, 0),
                               aura::ui::ButtonVariant::Danger)) {
        rules.clear();
        selection = -1;
        changed = true;
    }
    ImGui::EndDisabled();
    return changed;
}

enum class BatchEditRowTone { Ready, Unchanged, Problem };

struct BatchEditDisplayRow {
    const char* status;
    const char* before;
    const char* after;
    BatchEditRowTone tone;
    const char* fileName = nullptr;
};

static BatchEditDisplayRow PresentBatchEditRow(const RenamePreview& row) {
    const auto tone = row.status == u8"OK" ? BatchEditRowTone::Ready
        : (row.status == L(RenStatus_NoChange) || row.status == L(RenStatus_NoRules))
            ? BatchEditRowTone::Unchanged : BatchEditRowTone::Problem;
    return {row.status.c_str(), row.oldName.c_str(), row.newName.c_str(), tone};
}

static BatchEditDisplayRow PresentBatchEditRow(const aura::metadata::RuleEditRow& row) {
    const char* status = !row.error.empty() ? L(Batch_RuleEditUnsupportedRule)
        : row.blockedEmpty ? L(Batch_RuleEditBlocked)
        : row.changed ? u8"OK" : L(RenStatus_NoChange);
    const auto tone = !row.error.empty() || row.blockedEmpty ? BatchEditRowTone::Problem
        : row.changed ? BatchEditRowTone::Ready : BatchEditRowTone::Unchanged;
    return {status, row.oldValue.empty() ? L(Batch_RuleEditEmptyValue) : row.oldValue.c_str(),
            row.newValue.empty() ? L(Batch_RuleEditEmptyValue) : row.newValue.c_str(),
            tone, row.fileName.c_str()};
}

static void DrawBatchEditPreviewCell(const char* text, const char* fileName = nullptr) {
    ImGui::TextUnformatted(text);
    if (ImGui::IsItemHovered() && HarkenSearch::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        if (fileName) {
            ImGui::TextUnformatted(fileName);
            ImGui::Separator();
        }
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

template <typename Row>
static void DrawBatchEditPreviewTable(const std::vector<Row>& rows, const char* beforeLabel, const char* afterLabel) {
    if (!BeginTransientScrollbarTable("##BatchEditPreview", 3,
        ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
        ImVec2(0.0f, ImGui::GetContentRegionAvail().y))) return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(L(RenTable_Status), ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn(beforeLabel, ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(afterLabel, ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    const auto& theme = ThemeColors::current();
    const ImVec4 inactive = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    for (const auto& row : rows) {
        const auto display = PresentBatchEditRow(row);
        ImGui::TableNextRow();
        if (ImGui::TableNextColumn()) {
            const ImVec4 color = display.tone == BatchEditRowTone::Ready ? theme.controlAccent
                : display.tone == BatchEditRowTone::Problem ? theme.meterClip : inactive;
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            DrawBatchEditPreviewCell(display.status, display.fileName);
            ImGui::PopStyleColor();
        }
        if (ImGui::TableNextColumn()) DrawBatchEditPreviewCell(display.before, display.fileName);
        if (ImGui::TableNextColumn()) {
            const ImVec4 color = display.tone == BatchEditRowTone::Ready ? theme.controlAccent : inactive;
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            DrawBatchEditPreviewCell(display.after, display.fileName);
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndTable();
}

static void ExecuteBatchRename(AppState& state) {
    const aura::rename::BatchRenameExecutionLabels labels{
        u8"OK",
        L(RenStatus_Done),
        L(RenStatus_FileError),
        L(RenStatus_UnknownError),
    };
    const auto completedRenames = aura::rename::ExecuteEligibleRenames(
        state.renamePreviewList,
        labels,
        [&](int64_t recordId,
            const std::string& oldPath,
            const std::string& newName) {
            return RenameFileOnDisk(state, recordId, oldPath, newName);
        });

    // Register undo operation for successful renames (F-025)
    if (!completedRenames.empty()) {
        auto undoOp = std::make_unique<FileRenameOp>();
        for (const auto& completed : completedRenames) {
            undoOp->entries.push_back(
                {0, completed.oldPath, completed.newPath});
        }
        state.undoStack.push(std::move(undoOp));
    }

    state.setFolderHierarchy(state.database.getFolderHierarchy(state.settings.folderTreePathMode), state.currentDbPathUtf8);
    RefreshSearchResults(state, true);
    state.clearSelection();
}

static void DrawBatchRenameForm(AppState& state) {
    ImGui::SetNextItemWidth(-FLT_MIN);
    {
        // Build \0-separated combo string from localized mode names
        auto modeLabel = [](int i) { return GetRenameModeName((AppState::RenameMode)i); };
        std::string comboStr;
        for (int i = 0; i < (int)AppState::RenameMode::COUNT; ++i) {
            comboStr += modeLabel(i);
            comboStr += '\0';
        }
        comboStr += '\0';
        ImGui::Combo("##RenameMode", &state.renameModeIndex, comboStr.c_str());
    }

    // Mode description
    AppState::RenameMode currentMode = (AppState::RenameMode)state.renameModeIndex;
    DrawBatchEditRuleHint(GetRenameModeDescription(currentMode));

    // Input fields based on mode
    bool needsSearch = (currentMode == AppState::RenameMode::TextReplace ||
                       currentMode == AppState::RenameMode::RegexReplace ||
                       currentMode == AppState::RenameMode::DeleteText ||
                       currentMode == AppState::RenameMode::AddPrefix ||
                       currentMode == AppState::RenameMode::AddSuffix ||
                       currentMode == AppState::RenameMode::DeleteStartChars ||
                       currentMode == AppState::RenameMode::DeleteEndChars ||
                       currentMode == AppState::RenameMode::DeleteFromMatchedTextToEnd ||
                       currentMode == AppState::RenameMode::RemoveExtraBrackets ||
                       currentMode == AppState::RenameMode::InsertSequenceNumber ||
                       currentMode == AppState::RenameMode::ReplaceSpaces);

    bool needsReplace = (currentMode == AppState::RenameMode::TextReplace ||
                        currentMode == AppState::RenameMode::RegexReplace ||
                        currentMode == AppState::RenameMode::InsertSequenceNumber);
    const bool needsOccurrenceSelector =
        (currentMode == AppState::RenameMode::DeleteFromMatchedTextToEnd);

    if (needsSearch) {
        const char* searchLabel = L(RenField_Search);
        if (currentMode == AppState::RenameMode::AddPrefix ||
            currentMode == AppState::RenameMode::AddSuffix) {
            searchLabel = currentMode == AppState::RenameMode::AddPrefix ? L(RenField_Prefix) : L(RenField_Suffix);
        } else if (currentMode == AppState::RenameMode::DeleteStartChars ||
                  currentMode == AppState::RenameMode::DeleteEndChars) {
            searchLabel = L(RenField_CharCount);
        } else if (currentMode == AppState::RenameMode::RemoveExtraBrackets) {
            searchLabel = L(RenField_BracketType);
        } else if (currentMode == AppState::RenameMode::InsertSequenceNumber) {
            searchLabel = L(RenField_SeqFormat);
        } else if (currentMode == AppState::RenameMode::ReplaceSpaces) {
            searchLabel = L(RenField_ReplaceChar);
        } else if (currentMode == AppState::RenameMode::DeleteFromMatchedTextToEnd) {
            searchLabel = L(Ren_HitWord);
        }

        ImGui::Text("%s", searchLabel);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##RenameSearch", state.renameSearchBuffer, sizeof(state.renameSearchBuffer));
    }

    if (needsReplace) {
        const char* replaceLabel = L(RenField_ReplaceWith);
        if (currentMode == AppState::RenameMode::InsertSequenceNumber) {
            replaceLabel = L(RenField_Position);
        }
        ImGui::Text("%s", replaceLabel);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##RenameReplace", state.renameReplaceBuffer, sizeof(state.renameReplaceBuffer));
    }
    if (needsOccurrenceSelector) {
        ImGui::TextUnformatted(L(Main_MatchLocationLabel));
        std::string occurrenceItems = L(Occur_FirstHit);
        occurrenceItems.push_back('\0');
        occurrenceItems += L(Occur_LastHit);
        occurrenceItems.push_back('\0');
        occurrenceItems.push_back('\0');
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::Combo("##RenameDeleteToEndOccurrence", &state.renameDeleteToEndOccurrence, occurrenceItems.c_str());
    }

    ImGui::Spacing();

    // Add to queue button
    if (aura::ui::ActionButton(L(Batch_AddToQueue), ImVec2(150, 0))) {
        AppState::RenameRule rule;
        rule.mode = currentMode;
        rule.searchText = state.renameSearchBuffer;
        rule.replaceText = needsOccurrenceSelector
            ? (state.renameDeleteToEndOccurrence == 0 ? "first" : "last")
            : state.renameReplaceBuffer;

        // Generate description
        const char* modeName = GetRenameModeName(currentMode);
        if (currentMode == AppState::RenameMode::TextReplace ||
            currentMode == AppState::RenameMode::RegexReplace) {
            rule.description = std::string(modeName) + ": '" + rule.searchText + "' -> '" + rule.replaceText + "'";
        } else if (currentMode == AppState::RenameMode::AddPrefix ||
                  currentMode == AppState::RenameMode::AddSuffix) {
            rule.description = std::string(modeName) + ": '" + rule.searchText + "'";
        } else if (currentMode == AppState::RenameMode::DeleteStartChars ||
                  currentMode == AppState::RenameMode::DeleteEndChars) {
            rule.description = std::string(modeName) + ": " + rule.searchText;
        } else if (currentMode == AppState::RenameMode::DeleteFromMatchedTextToEnd) {
            rule.description = std::string(modeName) + ": '" + rule.searchText + "' (" +
                (rule.replaceText == "last" ? L(Occur_LastHit) : L(Occur_FirstHit)) + ")";
        } else {
            rule.description = modeName;
        }

        state.renameRuleQueue.push_back(rule);
        state.renamePreviewList.clear();

        // Clear input fields
        memset(state.renameSearchBuffer, 0, sizeof(state.renameSearchBuffer));
        memset(state.renameReplaceBuffer, 0, sizeof(state.renameReplaceBuffer));
    }
}

static void ValidateBatchEditPreview(AppState& state) {
    if (state.batchEditTarget == 0) {
        if (state.renamePreviewList.empty()) return;
        const auto selectedRecords = state.getSelectedRecords();
        if (state.renamePreviewDbPath != state.currentDbPathUtf8 ||
             state.renamePreviewList.size() != selectedRecords.size() ||
             !std::equal(state.renamePreviewList.begin(), state.renamePreviewList.end(),
                         selectedRecords.begin(), [](const RenamePreview& preview, const AudioRecord& record) {
                             return preview.recordId == record.id && preview.filePath == record.filePath &&
                                    preview.oldName == record.fileName;
                         })) {
            state.renamePreviewList.clear();
        }
    } else {
        ValidateBatchMetadataPreview(state);
    }
}

void DrawBatchEditPanel(AppState& state) {
    ReadingTextScope readingBatchEdit;
    const auto selectedCount = state.allSelected ? state.searchResults.size() :
        static_cast<size_t>(std::count_if(state.selectedIndicesSet.begin(), state.selectedIndicesSet.end(),
            [&](int index) { return index >= 0 && static_cast<size_t>(index) < state.searchResults.size(); }));
    const char* targets[] = {
        L(Batch_EditTargetFileName), L(Batch_EditTargetTitle), L(Batch_EditTargetDescription),
        L(Batch_EditTargetKeywords), L(Batch_EditTargetCategory),
    };
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(L(Batch_EditTarget));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180.0f * aura::ui::dpi::UiScale());
    if (ImGui::Combo("##BatchEditTarget", &state.batchEditTarget, targets, IM_ARRAYSIZE(targets))) {
        state.renamePreviewList.clear();
        InvalidateBatchMetadataPreview(state);
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::Text(L(Dlg_SelectedNFiles), static_cast<int>(selectedCount));
#ifdef __APPLE__
    if (state.batchEditTarget >= 0 && state.batchEditTarget < IM_ARRAYSIZE(targets)) {
        ImGui::TextWrapped(L(Batch_EditScopeFmt), targets[state.batchEditTarget]);
    }
#endif
    ImGui::Separator();

    ValidateBatchEditPreview(state);
    const bool fileNameTarget = state.batchEditTarget == 0;
    const auto layout = ResolveBatchEditPaneLayout();
    BeginTransientScrollbarChild("##BatchEditRules", ImVec2(layout.rulesWidth, layout.rulesHeight), true);
    ImGui::TextUnformatted(fileNameTarget ? L(Batch_RenameRules) : L(Batch_EditRules));
    ImGui::Separator();
    ImGui::TextUnformatted(L(Batch_OpMode));
    if (fileNameTarget) {
        DrawBatchRenameForm(state);
        if (DrawBatchEditQueue(state.renameRuleQueue, state.renameRuleSelectedIndex,
                [](const AppState::RenameRule& rule, bool&) { return rule.description; })) {
            state.renamePreviewList.clear();
        }
    } else {
        DrawBatchMetadataRuleForm(state);
        if (DrawBatchEditQueue(state.batchRuleEditRules, state.batchRuleEditSelectedIndex,
                [&state](aura::metadata::RuleEditRule& rule, bool& changed) {
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 0.0f));
                    changed = ImGui::Checkbox("##RuleEnabled", &rule.enabled) || changed;
                    ImGui::PopStyleVar();
                    ImGui::SameLine();
                    return DescribeBatchEditRule(rule, UsesKeywordRuleModes(state));
                })) {
            InvalidateBatchMetadataPreview(state);
        }
    }
    ImGui::EndChild();

    if (!layout.stacked) ImGui::SameLine();
    BeginTransientScrollbarChild("##BatchEditPreviewPane", ImVec2(0.0f, layout.previewHeight), true);
    ImGui::BeginDisabled(selectedCount == 0);
    if (aura::ui::ActionButton(L(Batch_GenPreview))) {
        if (fileNameTarget) GenerateBatchRenamePreview(state, state.getSelectedRecords());
        else aura::ui::RefreshBatchRuleEditPreview(state);
    }
    ImGui::EndDisabled();

    if (fileNameTarget) {
        if (!state.renamePreviewList.empty()) {
            int ready = 0;
            int unchanged = 0;
            int problems = 0;
            for (const auto& preview : state.renamePreviewList) {
                if (preview.status == u8"OK") ++ready;
                else if (preview.status == L(RenStatus_NoChange)) ++unchanged;
                else ++problems;
            }
            ImGui::Text(L(RenPreview_Summary), ready, unchanged, problems);
        }
    } else if (!state.batchRuleEditPreview.rows.empty()) {
        const auto& preview = state.batchRuleEditPreview;
        ImGui::Text(L(RenPreview_Summary), preview.changeCount, preview.unchangedCount,
                    preview.blockedCount + preview.errorCount);
    } else if (state.batchRuleEditStale) {
        ImGui::TextWrapped("%s", L(Batch_RuleEditStale));
    }
    ImGui::Separator();
    if (fileNameTarget) {
        DrawBatchEditPreviewTable(state.renamePreviewList, L(RenTable_OldName), L(RenTable_NewName));
    } else {
        DrawBatchEditPreviewTable(state.batchRuleEditPreview.rows, L(Batch_RuleEditOldValue), L(Batch_RuleEditNewValue));
    }
    ImGui::EndChild();

    ImGui::Separator();
    const bool canApply = fileNameTarget
        ? std::any_of(state.renamePreviewList.begin(), state.renamePreviewList.end(),
                      [](const RenamePreview& row) { return row.status == u8"OK" && row.willChange; })
        : state.batchRuleEditPreview.CanApply();
    ImGui::BeginDisabled(!canApply);
    if (aura::ui::ActionButton(fileNameTarget ? L(Batch_ExecRename) : L(Batch_RuleEditApplyBtn),
            ImVec2(150.0f, 0.0f), aura::ui::ButtonVariant::PrimarySearch)) {
        if (fileNameTarget) {
            ExecuteBatchRename(state);
            state.renameRuleQueue.clear();
            state.renamePreviewList.clear();
            state.renameRuleSelectedIndex = -1;
        } else {
            aura::ui::ApplyBatchRuleEdit(state);
        }
    }
    ImGui::EndDisabled();
    if (!fileNameTarget && !state.batchRuleEditMessage.empty()) {
        ImGui::SameLine();
        const auto& theme = ThemeColors::current();
        ImGui::TextColored(state.batchRuleEditFailed ? theme.meterClip : theme.controlAccent,
                           "%s", state.batchRuleEditMessage.c_str());
    }
}
