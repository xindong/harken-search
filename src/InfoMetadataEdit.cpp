// 信息面板编辑元数据的一次会话：进入编辑、离开前询问保存、交给后台写库、写完收尾。
// 函数体从 main.cpp 原样搬来；入口说明见 InfoMetadataEdit.h 和 FileInfoPanel.h。

#include "InfoMetadataEdit.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "FileInfoPanel.h"
#include "HarkenMeta.h"
#include "HarkenSearchWidgets.h"
#include "InfoEditSession.h"
#include "InfoPageNavigation.h"
#include "Localization.h"
#include "ThemeInspector.h"
#include "UIRenderer.h"
#include "UndoSystem.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"
#include "platform/win32_compat.h"

#include "imgui.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

static InfoEditValues CurrentInfoEditValues(const AppState& state) {
    return {state.metadataDescBuffer,state.metadataKeywordsBuffer,state.metadataCategoryBuffer,
            state.metadataHarkenCategoryBuffer,state.metadataHarkenFunctionBuffer};
}

bool RequestInfoMetadataLeave(AppState& state, std::function<void()> afterLeave) {
    if (!state.infoEditSession.active) return false;
    const bool alreadyPending=state.infoEditSession.awaitingChoice;
    if (!state.infoEditSession.RequestLeave(CurrentInfoEditValues(state))) {
        state.metadataEditMode=false;
        state.metadataBatchMode=false;
        state.metadataBatchIds.clear();
        state.infoEditRecords.clear();
        return false;
    }
    if (!alreadyPending) state.infoEditAfterLeave=std::move(afterLeave);
    return true;
}

void GuardInfoMetadataContext(AppState& state) {
    if (!state.infoEditSession.active) return;
    int64_t selectedId=state.currentFileId;
    if (state.selectedResultIndex>=0 && state.selectedResultIndex<(int)state.searchResults.size())
        selectedId=state.searchResults[state.selectedResultIndex].id;
    const bool leaving = selectedId!=state.infoEditSelectionId ||
        state.viewMode==ViewMode::Browser || !state.panelFileInfo.visible ||
        state.settings.infoPages.selected!=0 || !state.settings.infoPages.IsVisible(InfoPage::Metadata,true);
    if (leaving && !state.infoEditSession.awaitingChoice) {
        const bool visible=state.panelFileInfo.visible;
        const auto pages=state.settings.infoPages;
        RequestInfoMetadataLeave(state,[&state,visible,pages] {
            state.panelFileInfo.visible=visible; state.settings.infoPages=pages; state.settingsDirty=true;
        });
    }
    if (state.infoEditSession.awaitingChoice) {
        state.panelFileInfo.visible=true;
        state.settings.infoPages.visibleMask=state.infoEditVisibleMask;
        state.settings.infoPages.selected=0;
    }
}

void BeginInfoMetadataEdit(AppState& state, const AudioRecord& record) {
    if (record.id<=0 || state.infoEditSession.active || state.dbSwitchInProgress) return;
    state.infoEditRecords.clear();
    if (state.selectedIndicesSet.size()>1) {
        for (int i:state.selectedIndicesSet)
            if(i>=0 && i<(int)state.searchResults.size()) state.infoEditRecords.push_back(state.searchResults[i]);
    }
    if (state.infoEditRecords.empty()) state.infoEditRecords.push_back(record);
    state.metadataBatchMode=state.infoEditRecords.size()>1;
    state.metadataBatchIds.clear();
    for (const auto& item:state.infoEditRecords) state.metadataBatchIds.push_back(item.id);
    state.metadataEditFileId=record.id;
    state.infoEditViewMode=state.viewMode;
    state.infoEditSelectionId=record.id;
    state.infoEditDatabasePath=state.database.getMainDbPath();
    state.infoEditVisibleMask=state.settings.infoPages.visibleMask;
    strncpy_s(state.metadataDescBuffer,sizeof(state.metadataDescBuffer),state.metadataBatchMode?"":record.description.c_str(),_TRUNCATE);
    strncpy_s(state.metadataKeywordsBuffer,sizeof(state.metadataKeywordsBuffer),state.metadataBatchMode?"":record.keywords.c_str(),_TRUNCATE);
    strncpy_s(state.metadataCategoryBuffer,sizeof(state.metadataCategoryBuffer),state.metadataBatchMode?"":record.category.c_str(),_TRUNCATE);
    const HarkenMeta::Values harkenValues =
        HarkenMeta::Parse(state.metadataBatchMode ? std::string() : record.getMeta("harken_meta"));
    strncpy_s(state.metadataHarkenCategoryBuffer,sizeof(state.metadataHarkenCategoryBuffer),
              harkenValues.category.c_str(),_TRUNCATE);
    strncpy_s(state.metadataHarkenFunctionBuffer,sizeof(state.metadataHarkenFunctionBuffer),
              harkenValues.function.c_str(),_TRUNCATE);
    state.infoEditSession.Begin(CurrentInfoEditValues(state));
    state.infoEditError.clear();
    state.infoEditAfterLeave={};
    state.metadataEditMode=true;
}

// 离开 Info 编辑时的收尾：保存成功和「不保存」走同一段。
static void FinishInfoMetadataLeave(AppState& state) {
    state.metadataEditMode=false; state.metadataBatchMode=false; state.metadataBatchIds.clear();
    state.infoEditRecords.clear(); state.infoEditError.clear();
    auto after=std::move(state.infoEditAfterLeave); state.infoEditAfterLeave={};
    if(after) after();
}

// 返回 true 表示已经把写入交给后台会话；false 表示同步校验没过。
static bool SaveInfoMetadataDraft(AppState& state) {
    state.infoEditError.clear();
    if (state.database.getMainDbPath()!=state.infoEditDatabasePath || state.infoEditRecords.empty()) return false;
    const auto values=CurrentInfoEditValues(state);
    const auto& old=state.infoEditSession.original;
    const bool desc=values.description!=old.description, keys=values.keywords!=old.keywords, cat=values.category!=old.category;
    const bool harkenChanged = values.harkenCategory!=old.harkenCategory ||
        values.harkenFunction!=old.harkenFunction;
    MetadataEditPatch basePatch;
    if(desc) basePatch.setDescription(values.description);
    if(keys) basePatch.setKeywords(values.keywords);
    if(cat) basePatch.setCategory(values.category);
    auto undo=std::make_shared<MetadataPatchOp>();
    undo->editKind = state.metadataBatchMode ? MetadataUndoKind::BatchEdit : MetadataUndoKind::Edit;
    if (basePatch.fields.size() == 1) undo->targetColumn = basePatch.fields.begin()->first;
    else if (basePatch.fields.empty() && harkenChanged) undo->targetColumn = "harken_meta";
    std::vector<int64_t> ids;
    std::vector<std::pair<int64_t, MetadataEditPatch>> perFile;
    for(const auto& original:state.infoEditRecords) {
        // Resolve by the captured identity, never by the new selection.
        const auto current=state.database.getFileById(original.id);
        if(current.id!=original.id || current.filePath!=original.filePath) return false;
        if (Platform::FileSystem::IsNetworkPath(original.filePath)) {
            state.infoEditError = L(Write_BlockedNetworkLibrary);
            return false;
        }
        if (!Platform::FileSystem::Exists(original.filePath)) return false;
        MetadataPatchEntry entry; entry.fileId=original.id;
        if(desc) { entry.oldValues["description"]=current.description; entry.newValues["description"]=values.description; }
        if(keys) { entry.oldValues["keywords"]=current.keywords; entry.newValues["keywords"]=values.keywords; }
        if(cat) { entry.oldValues["category"]=current.category; entry.newValues["category"]=values.category; }
        MetadataEditPatch filePatch = basePatch;
        if(harkenChanged) {
            // Batch edits start from empty buffers, so only the field the user
            // touched may be written; the untouched one must keep its value.
            HarkenMeta::Update update;
            update.setCategory = values.harkenCategory != old.harkenCategory;
            update.category = values.harkenCategory;
            update.setFunction = values.harkenFunction != old.harkenFunction;
            update.function = values.harkenFunction;
            update.setSource = true;
            update.source = "manual";
            const std::string oldHarken = current.getMeta("harken_meta");
            const std::string newHarken = HarkenMeta::Merge(oldHarken, update);
            filePatch.set("harken_meta", newHarken);
            entry.oldValues["harken_meta"]=oldHarken;
            entry.newValues["harken_meta"]=newHarken;
        }
        undo->entries.push_back(std::move(entry)); ids.push_back(original.id);
        perFile.emplace_back(original.id, std::move(filePatch));
    }
    if (ids.empty()) return false;
    auto* appState = &state;
    // 多选时这条就是批量改元数据；写库搬到后台，提示框等完成回调再解。
    // perFile 与 ids/basePatch 二选一，与上面的 harkenChanged 分支一致。
    const bool perFilePatch = harkenChanged;
    if (!state.StartMetadataBatch(
            [appState, idsToApply = std::move(ids), appliedPatch = basePatch,
             perFileItems = std::move(perFile), perFilePatch]
            (AppState::MetadataBatchSink& sink, std::atomic<bool>* cancelFlag) {
                const auto report = [&sink](const MetadataPatchProgress& progress) {
                    sink(progress.done, progress.total, progress.verifying);
                };
                if (perFilePatch) {
                    return appState->database.applyMetadataPatchMany(
                        perFileItems, report, cancelFlag);
                }
                return appState->database.applyMetadataPatchBatch(
                    idsToApply, appliedPatch, report, cancelFlag);
            },
            [appState, undo](const BatchMetadataApplyResult& res, bool crashed) {
                if (crashed || res.cancelled || res.failed != 0 || res.success != res.total) {
                    appState->infoEditError = res.errors.empty()
                        ? std::string(L(Info_SaveFailedKeepEditing)) : res.errors.front();
                    return;
                }
                appState->undoStack.push(std::unique_ptr<UndoOperation>(
                    new MetadataPatchOp(std::move(*undo))));
                appState->database.invalidateFacetQueryCache();
                g_forceMetaCacheInvalidate=true;
                RefreshSearchResults(*appState,false);
                if (appState->infoEditSession.Resolve(true, true)) FinishInfoMetadataLeave(*appState);
            })) {
        state.infoEditError = L(Task_MetadataBusy);
        return false;
    }
    return true;
}

#ifdef __APPLE__
static void CancelInfoMetadataLeave(AppState& state) {
    if (!state.infoEditSession.CancelLeave()) return;
    state.infoEditAfterLeave = {};
    state.infoEditError.clear();

    if (state.viewMode == ViewMode::Browser) state.viewMode = state.infoEditViewMode;

    // A click may already have changed selection and started another preview.
    // Restore by identity, never by the row number before a sort or refresh.
    const auto& rows = state.searchResults;
    const auto edited = std::find_if(rows.begin(), rows.end(), [&](const AudioRecord& row) {
        return row.id == state.metadataEditFileId;
    });
    if (edited == rows.end()) {
        // A new filter may hide the row. Keep the captured draft and its write
        // target intact, but don't ask again until the next selection change.
        const int selected = state.selectedResultIndex;
        state.infoEditSelectionId = selected >= 0 && selected < static_cast<int>(rows.size())
            ? rows[selected].id : state.currentFileId;
        return;
    }
    state.infoEditSelectionId = edited->id;
    const int index = static_cast<int>(edited - rows.begin());
    if (state.selectedResultIndex == index) return;
    state.clearSelection();
    state.selectedIndicesSet.insert(index);
    if (state.metadataBatchMode) {
        const std::set<int64_t> ids(state.metadataBatchIds.begin(), state.metadataBatchIds.end());
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            if (ids.count(rows[i].id)) state.selectedIndicesSet.insert(i);
        }
    }
    state.lastClickedIndex = index;
    state.scrollToSelected = true;
    state.audioEngine.stop();
    state.beginAudioTargetFromSearchResult(index);
    state.audioEngine.loadFileAsync(edited->filePath, false);
    ResetWaveformZoom(state);
    ScheduleDeferredWaveformDetail(state, edited->filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    state.syncToTab();
}
#endif

void RenderInfoMetadataLeavePrompt(AppState& state) {
    const char* title=L(Info_SaveBeforeLeaving);
    // 后台保存完成时状态已经解了，这一帧只负责把弹窗收掉。
    if (!state.infoEditSession.awaitingChoice && !ImGui::IsPopupOpen(title)) return;
    if (state.infoEditSession.awaitingChoice && !ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    bool resolved=false;
    if (aura::ui::BeginAlertDialog(title,title,ImGuiWindowFlags_AlwaysAutoResize,false)) {
        if (!state.infoEditSession.awaitingChoice) {
            // BeginAlertDialog positions the cursor below its caption. Even the
            // final frame after an async save must submit a content item.
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::CloseCurrentPopup();
        } else {
        ImGui::TextUnformatted(L(Info_SaveBeforeLeavingBody));
        if (!state.infoEditError.empty()) ImGui::TextWrapped("%s",state.infoEditError.c_str());
        const bool saving = state.metadataBatch.Active();
        if (saving) {
            const auto live = state.metadataBatch.Snapshot();
            ImGui::TextDisabled("%s  %d / %d", L(Task_MetadataBatch), live.done, live.total);
        }
        if (saving) ImGui::BeginDisabled();
        const bool yes=aura::ui::ActionButton(L(Info_SaveYes),ImVec2(140,0), aura::ui::ButtonVariant::PrimarySearch);
        ThemeInspector::RegisterLastItem("info.saveYes",L(Info_SaveYes),"src/main.cpp");
        ImGui::SameLine();
        const bool no=aura::ui::ActionButton(L(Info_SaveNo),ImVec2(140,0), aura::ui::ButtonVariant::Quiet);
        ThemeInspector::RegisterLastItem("info.saveNo",L(Info_SaveNo),"src/main.cpp");
#ifdef __APPLE__
        ImGui::SameLine();
        const bool cancel = aura::ui::ActionButton(L(Cancel), ImVec2(140,0), aura::ui::ButtonVariant::Secondary);
        if (!saving && !yes && !no && (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
            CancelInfoMetadataLeave(state);
            ImGui::CloseCurrentPopup();
        }
#endif
        if (saving) ImGui::EndDisabled();
        if (!saving && (yes || no)) {
            if (!yes) {
                resolved=state.infoEditSession.Resolve(false,true);
                if(resolved) ImGui::CloseCurrentPopup();
            } else if (!SaveInfoMetadataDraft(state)) {
                if (state.infoEditError.empty()) state.infoEditError=L(Info_SaveFailedKeepEditing);
            }
            // 保存已交给后台会话：结果回来时由完成回调 Resolve，这里不先解。
        }
        }
        aura::ui::EndAlertDialog();
    }
    if (resolved) FinishInfoMetadataLeave(state);
}
