// 从 CSV 导入 UCS 分类信息：确认弹窗、写入数据库、结果弹窗。
// 函数体从 main.cpp 原样搬来；入口说明见 UcsCsvImport.h。

#include "UcsCsvImport.h"

#include "AppState.h"
#include "Database.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"

#include "imgui.h"

#include <cstdio>
#include <string>

static void RunUcsCsvImport(AppState& state) {
    if (state.ucsCsvImportPath.empty()) return;
    state.ucsCsvImportFeedback.clear();
    state.showUcsCsvResultPopup = false;
    std::string csv;
    if (!Platform::FileSystem::ReadFileBinaryText(state.ucsCsvImportPath, csv)) {
        state.ucsCsvImportFeedback = L(UcsCsv_ReadFailed);
        state.showUcsCsvResultPopup = true;
        return;
    }
    const auto result = state.database.importUcsMetadataCsv(csv);
    if (!result.success) {
        char failure[512];
        std::snprintf(failure, sizeof(failure), L(UcsCsv_ImportFailedFmt), result.error.c_str());
        state.ucsCsvImportFeedback = failure;
        state.showUcsCsvResultPopup = true;
        return;
    }
    char summary[256];
    std::snprintf(summary, sizeof(summary), L(UcsCsv_ResultSummaryFmt),
                  result.written, result.skipped, result.conflicts, result.inserted);
    state.ucsCsvImportFeedback = summary;
    state.showUcsCsvResultPopup = true;
    if (result.written > 0) {
        RefreshSearchResults(state, true);
        state.syncToTab();
    }
}

void DrawUcsCsvImportConfirmPopup(AppState& state) {
    if (state.showUcsCsvImportConfirm) {
        ImGui::OpenPopup(L(UcsCsv_ImportTitle));
        state.showUcsCsvImportConfirm = false;
    }
    if (aura::ui::BeginAlertDialog(L(UcsCsv_ImportTitle), L(UcsCsv_ImportTitle))) {
        { ReadingTextScope _readingPopup;
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        ImGui::TextUnformatted(L(UcsCsv_ImportConfirm));
        ImGui::Spacing();
        ImGui::TextUnformatted(state.ucsCsvImportPath.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (aura::ui::ActionButton(L(UcsCsv_ImportRun), ImVec2(120, 0), aura::ui::ButtonVariant::PrimarySearch)) {
            RunUcsCsvImport(state);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (aura::ui::ActionButton(L(UcsCsv_ImportCancel), ImVec2(120, 0))) {
            state.ucsCsvImportPath.clear();
            state.ucsCsvImportFeedback.clear();
            ImGui::CloseCurrentPopup();
        }
        }
        aura::ui::EndAlertDialog();
    }
}

void DrawUcsCsvWriteResultPopup(AppState& state) {
    if (state.showUcsCsvResultPopup) {
        ImGui::OpenPopup(L(UcsCsv_ResultTitle));
        state.showUcsCsvResultPopup = false;
    }
    if (aura::ui::BeginAlertDialog(L(UcsCsv_ResultTitle), L(UcsCsv_ResultTitle))) {
        { ReadingTextScope _readingPopup;
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        ImGui::TextUnformatted(state.ucsCsvImportFeedback.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (aura::ui::ActionButton(L(OK), ImVec2(120, 0))) {
            state.ucsCsvImportFeedback.clear();
            state.ucsCsvImportPath.clear();
            ImGui::CloseCurrentPopup();
        }
        }
        aura::ui::EndAlertDialog();
    }
}
