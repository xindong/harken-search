// 从数据库移除一个文件夹（不动磁盘文件）：确认弹窗、后台删除、完成后刷新文件夹树和各级缓存。
// 函数体从 main.cpp 原样搬来；入口说明见 FolderRemoval.h。

#include "FolderRemoval.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "BrowserSystemFolderSearchPolicy.h"
#include "Database.h"
#include "HarkenSearchWidgets.h"
#include "LibraryTaskProgress.h"
#include "Localization.h"
#include "MemoryBudget.h"
#include "MiniWaveTextureCache.h"
#include "PathUtils.h"
#include "ThemeInspector.h"
#include "UIRenderer.h"
#include "WaveformCacheRemoval.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string>
#include <utility>

void RequestRemoveFolderFromDatabase(AppState& state, const std::string& folderPath) {
    if (folderPath.empty()) return;
    state.pendingRemoveFolderDbPath = folderPath;
    state.pendingRemoveFolderDbGeneration = state.backfillDbGeneration;
    state.showRemoveFolderDbConfirm = true;
}

static void RefreshFolderTreeAfterDbRemoval(AppState& state, const std::string& target) {
    FolderInfo refreshedTree = state.database.getFolderHierarchyFromIndex(state.settings.folderTreePathMode);
    if (refreshedTree.subfolders.empty()) {
        refreshedTree = state.database.getFolderHierarchy(state.settings.folderTreePathMode);
    }
    const auto removedFolder = [&](const std::string& path) {
        const auto canonical = HarkenSearch::CanonicalFolderPath(path);
        if (canonical.empty() ||
            (canonical != target && !aura::browser::IsSystemFolderAncestorOf(target, canonical))) return false;
        const auto contains = [&](auto&& self, const FolderInfo& node) -> bool {
            return HarkenSearch::CanonicalFolderPath(node.path) == canonical ||
                std::any_of(node.subfolders.begin(), node.subfolders.end(),
                    [&](const FolderInfo& child) { return self(self, child); });
        };
        return !contains(contains, refreshedTree);
    };
    if (state.folderFilterActive && removedFolder(state.selectedFolderPath)) {
        state.folderFilterActive = false;
        state.selectedFolderPath.clear();
        state.currentTab().folderFilterActive = false;
        state.currentTab().selectedFolderPath.clear();
    }
    if (removedFolder(state.uiState.pendingFolderPath)) {
        state.uiState.pendingFolderPath.clear();
        state.uiState.pendingFolderTime = 0.0;
    }
    state.setFolderHierarchy(std::move(refreshedTree), state.currentDbPathUtf8);
    state.folderSearchHits.clear();
    state.folderSearchDirectHits.clear();
    state.folderSearchExpandPaths.clear();
    state.lastFolderSearch.clear();
    state.folderTreeScrollTarget.clear();
    state.folderTreeCollapseAll = true;
}

void FinalizeFolderSubtreeDbRemoval(AppState& state,
                                    const std::string& targetPath,
                                    const FolderSubtreeRemovalResult& result) {
    using Phase = HarkenSearch::LibraryTaskPhase;
    state.folderRemovalDetails = false;
    state.folderRemovalCount = result.removedFiles;
    state.folderRemovalError = result.error;
    if (result.status == FolderSubtreeRemovalStatus::NoMatch) {
        state.folderRemovalPhase = Phase::NoMatch;
        return;
    }
    if (result.status == FolderSubtreeRemovalStatus::Failed) {
        state.folderRemovalPhase = Phase::Failed;
        return;
    }

    state.folderRemovalPhase = Phase::Succeeded;
    const std::string canonTarget = HarkenSearch::CanonicalFolderPath(targetPath);
    const std::string loadedPath = state.audioEngine.getLoadedFilePath();
    const auto removedPath = [&](const std::string& path) {
        return std::binary_search(result.removedPaths.begin(), result.removedPaths.end(), path);
    };
    const bool loadedFileRemoved = removedPath(loadedPath);
    const bool currentRecordRemoved =
        result.removedFiles > 0 && state.currentFileId > 0 &&
        state.database.getFileById(state.currentFileId).id <= 0;
    if (std::any_of(state.selectedIndicesSet.begin(), state.selectedIndicesSet.end(),
            [&](int index) {
                return index >= 0 && static_cast<size_t>(index) < state.searchResults.size() &&
                    removedPath(state.searchResults[index].filePath);
            })) {
        state.clearSelection();
    }
#ifdef _WIN32
    const std::string folderPrefix = canonTarget + "\\";
    aura::waveform::ClearWaveformUiCachesMatching(state, g_miniWaveTextureCache, [&](const std::string& path) {
        return path.size() >= folderPrefix.size() &&
            _strnicmp(path.c_str(), folderPrefix.c_str(), folderPrefix.size()) == 0;
    }, DeleteMiniWaveTexture);
#else
    // Use the committed row paths so case-distinct Mac folders keep their cache entries.
    if (state.memoryBudget) {
        for (const auto& path : result.removedPaths)
            state.memoryBudget->unregisterEntry(MemoryBudget::CacheType::Waveform, path);
    }
    aura::waveform::ClearRemovedWaveformUiCaches(
        state, g_miniWaveTextureCache, result.removedPaths, DeleteMiniWaveTexture);
#endif
    if (loadedFileRemoved || currentRecordRemoved) {
        state.audioEngine.stop();
        state.audioEngine.clearCurrentWaveformVisual();
        state.currentFileId = -1;
    }

    state.database.discardFolderRemovalReadCaches();
    RefreshFolderTreeAfterDbRemoval(state, canonTarget);
    state.currentCoverFacets.clear();
    state.currentPathFacets.clear();
    state.bumpFacetsGen();
    ForceCoverWallReload(state);
    RefreshSearchResults(state, true);
}

void StartFolderSubtreeRemoval(AppState& state, const std::string& path, int64_t generation) {
    if (path.empty() || state.folderRemoval.Active()) return;
    ++state.folderRemovalSerial;
    if (state.dbSwitchInProgress || !state.database.isOpen() || generation != state.backfillDbGeneration) {
        FinalizeFolderSubtreeDbRemoval(state, path,
            {FolderSubtreeRemovalStatus::Failed, 0, false, L(Task_RemoveLibraryChanged)});
        return;
    }
    try {
        if (state.folderRemoval.Start(generation, path, [database = &state.database](const std::string& target) {
                try {
                    return database->removeFolderSubtreeFromLibraryOnWorker(target);
                } catch (const std::exception& error) {
                    return FolderSubtreeRemovalResult{FolderSubtreeRemovalStatus::Failed, 0, false, error.what()};
                } catch (...) {
                    return FolderSubtreeRemovalResult{FolderSubtreeRemovalStatus::Failed};
                }
            })) {
            state.folderRemovalPhase = HarkenSearch::LibraryTaskPhase::Running;
            state.folderRemovalDetails = false;
            state.folderRemovalError.clear();
        }
    } catch (const std::exception& error) {
        FinalizeFolderSubtreeDbRemoval(state, path,
            {FolderSubtreeRemovalStatus::Failed, 0, false, error.what()});
    }
}

void PumpFolderSubtreeRemoval(AppState& state) {
    if (auto completed = state.folderRemoval.Poll(state.backfillDbGeneration)) {
        FinalizeFolderSubtreeDbRemoval(state, completed->path, completed->result);
    }
}

void RenderRemoveFolderDbConfirmPopup(AppState& state) {
    const char* kPopupTitle = L(Misc_ClearFolderCache);
    if (state.showRemoveFolderDbConfirm) {
        ImGui::OpenPopup(kPopupTitle);
        state.showRemoveFolderDbConfirm = false;
    }

    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(520.0f, viewport->WorkSize.x - 24.0f), 0.0f), ImGuiCond_Appearing);
    if (!aura::ui::BeginAlertDialog(kPopupTitle, kPopupTitle)) {
        return;
    }
    { ReadingTextScope _readingPopup;  // dialog body is a reading surface
    EscClosePopup();

    const std::string targetPath = state.pendingRemoveFolderDbPath;
    ImGui::TextWrapped(L(Main_ClearPathExplainWrap));    ImGui::Spacing();
    ImGui::TextWrapped("%s", targetPath.c_str());
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.56f, 0.16f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.70f, 0.22f, 0.17f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.46f, 0.12f, 0.10f, 1.0f));
    if (aura::ui::ActionButton(L(Main_RemoveBtnReuse), ImVec2(96, 0), aura::ui::ButtonVariant::Danger)) {
        StartFolderSubtreeRemoval(state, targetPath, state.pendingRemoveFolderDbGeneration);
        state.pendingRemoveFolderDbPath.clear();
        ImGui::CloseCurrentPopup();
    }
    ThemeInspector::RegisterLastItem("folder.remove.confirm.library");
    ImGui::PopStyleColor(3);

    ImGui::SameLine();
    if (aura::ui::ActionButton(L(Main_CancelBtn4), ImVec2(96, 0), aura::ui::ButtonVariant::Quiet)) {
        state.pendingRemoveFolderDbPath.clear();
        ImGui::CloseCurrentPopup();
    }

    }
    aura::ui::EndAlertDialog();
}
