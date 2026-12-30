// 文件浏览器的导航、选中和试听，以及“点文件夹自动播放第一条”的等待与触发。
// 函数体从 main.cpp 原样搬来；入口说明见 BrowserNavigation.h。

#include "BrowserNavigation.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "FileBrowser.h"
#include "FolderAutoplayWait.h"
#include "FolderTreeContextActions.h"
#include "Localization.h"
#include "MainPathText.h"
#include "PathUtils.h"
#include "UIRenderer.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

// A pending folder-click audition belongs to the view it was requested in.
bool FolderAutoplayViewMatches(const AppState& state,
                                      aura::folder_autoplay::View view) {
    switch (view) {
        case aura::folder_autoplay::View::Database:
            return state.viewMode == ViewMode::Database;
        case aura::folder_autoplay::View::Browser:
            return state.viewMode == ViewMode::Browser;
        case aura::folder_autoplay::View::Playlist:
            return state.viewMode == ViewMode::Playlist;
        default:
            return false;
    }
}

// Arm the shared wait slot for a new folder-click intent. The epoch is a
// click-scope counter (distinct from any search request id): it only advances
// when the user clicks again or the scope changes, so a same-scope refresh that
// supersedes the original request can still satisfy the intent.
void RequestFolderAutoplay(AppState& state,
                                  aura::folder_autoplay::View view,
                                  const std::string& path) {
    ++state.folderAutoplayClickEpoch;
    state.folderAutoplayPending.Request(view, path, state.folderAutoplayClickEpoch);
}

void SyncBrowserPathBuffer(AppState& state) {
    std::snprintf(state.browserPathBuffer, sizeof(state.browserPathBuffer),
                  "%s", state.fileBrowser.getCurrentPath().c_str());
}

void NavigateBrowserToFolder(AppState& state,
                                    const std::string& folderPath,
                                    BrowserScope scope) {
    if (folderPath.empty()) {
        return;
    }
    state.fileBrowser.navigateTo(folderPath);
    state.fileBrowser.setScope(scope);
    if (scope == BrowserScope::RecursiveAudio) {
        state.fileBrowser.buildRecursiveEntries();
    }
    state.fileBrowser.setSelectedIndex(-1);
    state.browserSelectedIndicesSet.clear();
    state.browserLastClickedIndex = -1;
    state.browserSortPath.clear();
    SyncBrowserPathBuffer(state);
}

// REQ-20261209-FOLDER-CLICK-AUTOPLAY-FIRST
// A folder click in the browser view arms the shared wait slot with the directory
// it just entered and that navigation's epoch, so only the scan of that same
// directory may audition anything.
void RequestBrowserFolderClickAutoplay(AppState& state) {
    state.folderAutoplayPending.Request(aura::folder_autoplay::View::Browser,
                                        state.fileBrowser.getCurrentPath(),
                                        state.fileBrowser.navigationEpoch());
}

std::string ResolveBrowserEntryFolderPath(const FileEntry& entry) {
    if (entry.isDirectory) {
        return entry.fullPath;
    }
    try {
        return HarkenSearch::DisplayFolderFromFilePath(entry.fullPath);
    } catch (...) {
        return std::string();
    }
}

bool AddBrowserFolderToQuickPaths(AppState& state, const std::string& folderPath) {
    if (folderPath.empty()) {
        return false;
    }
    std::string folderName;
    try { folderName = BaseNameFromUtf8Path(folderPath); } catch (...) {}
    if (folderName.empty()) {
        folderName = folderPath;
    }
    if (!AddFolderShortcutIfMissing(state, folderName, folderPath, true)) {
        return false;
    }
    MarkSettingsDirty(state);
    return true;
}

void OpenFolderShortcut(AppState& state, const FolderShortcut& shortcut) {
    if (shortcut.openInBrowser) {
        state.viewMode = ViewMode::Browser;
        NavigateBrowserToFolder(state, shortcut.path, state.fileBrowser.getScope());
        if (state.settings.autoplayFolderOnClick) {
            RequestBrowserFolderClickAutoplay(state);
        } else {
            state.folderAutoplayPending.Clear();
        }
    } else {
        state.selectedFolderPath = HarkenSearch::CanonicalFolderPath(shortcut.path);
        state.folderFilterActive = true;
        state.viewMode = ViewMode::Database;
        state.preferDeferredCountForNextRefresh = true;
        RefreshSearchResults(state, true);
        // REQ-20261209-FOLDER-CLICK-AUTOPLAY-FIRST: a database folder shortcut is a
        // folder click on the left panel too, so it arms the same shared wait slot.
        if (state.settings.autoplayFolderOnClick) {
            RequestFolderAutoplay(state, aura::folder_autoplay::View::Database,
                                  state.selectedFolderPath);
        } else {
            state.folderAutoplayPending.Clear();
        }
    }
    state.syncToTab();
}

void QueueBrowserFolderScan(AppState& state, const std::string& folderPath) {
    if (folderPath.empty()) {
        return;
    }
    PrepareQuickScanDialogForPath(state, folderPath);
}

void QueueBrowserFolderLibraryAdd(AppState& state, const std::string& folderPath) {
    if (folderPath.empty()) {
        return;
    }
    PrepareQuickScanDialogForPath(state, folderPath);
}

// RQ-20260817-01 other-differences-audit
// keyboard-selection-parity: Browser Up/Down walks filteredRows, skips directories, auditions the selected file.
// context-menu-parity: Browser audio rows reuse Edit_EditFilename, Ctx_DeleteFromFS,
// Edit_RevealInExplorer, and Ctx_CopyFilePath (Ctrl+Alt+C).
// selection-mode-parity: Existing Browser click/Ctrl/Shift selection is unchanged; directory rows stay folder actions.
// retained: directory rows are not keyboard-selected.
// Browser has no remove-from-database action because unindexed files are not in the database.
// follow-up not in this card (本卡不实现，需产品治理总管另开卡): batch rename/rating/color/metadata edit;
// desktop EXE QA.
void BeginBrowserPathAudition(AppState& state,
                                     const FileEntry& entry,
                                     bool playWhenReady) {
    if (entry.isDirectory || entry.fullPath.empty()) {
        return;
    }
    state.audioEngine.loadFileAsync(entry.fullPath, playWhenReady);
    state.currentFileId = -1;
    ScheduleDeferredWaveformDetail(state, entry.fullPath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    ResetWaveformZoom(state);
}

// REQ-20261209-FOLDER-CLICK-AUTOPLAY-FIRST
// Folder clicks on either surface route their "audition the first audio" wish
// through one wait slot (view + path + generation). The newest click wins and a
// delivery from an older generation is dropped, so rapid clicking cannot play a
// stale folder. Below are only the two consumers of that slot.

// Database view: the folder row is played from the applied search results, in the
// list's own order, because that is the list the user is looking at.
static bool IsAuditionableAudioRecord(const AudioRecord& record) {
    if (record.filePath.empty()) {
        return false;
    }
    return FileBrowser::isAudioFile(aura::folder_autoplay::NormalizeExtension(record.extension));
}

void PlayFirstAudioOfFilteredFolder(AppState& state) {
    const int position = aura::folder_autoplay::FirstAudioRowPosition(
        state.searchResults.size(),
        [&state](std::size_t i) -> const AudioRecord& { return state.searchResults[i]; },
        IsAuditionableAudioRecord);
    if (position < 0) {
        // Empty folder, no audio rows, or a filter that matched nothing: play nothing.
        return;
    }
    const AudioRecord& record = state.searchResults[(size_t)position];
    if (state.audioEngine.isLoaded()) {
        state.audioEngine.stop();
    }
    state.audioEngine.loadFileAsync(record.filePath, true);
    ScheduleDeferredWaveformDetail(state, record.filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    ResetWaveformZoom(state);
    MarkFilePlayed(state, record.filePath, record.id, false);
    // Audition only: the click still filters and keeps the list selection where it
    // was, so the deferred load target is set without moving selectedResultIndex.
    state.pendingAudioTargetFileId = (record.id > 0) ? record.id : -1;
    state.pendingAudioTargetPath = record.filePath;
}

// REQ-20261209-FOLDER-CLICK-AUTOPLAY-FIRST
// Browser view consumer: audition the first audio row the user actually sees,
// i.e. first in the sorted + filtered display order of the browser list.
void MaybeAutoplayFirstBrowserAudio(AppState& state,
                                           const std::vector<FileEntry>& entries,
                                           const std::vector<int>& visibleRows) {
    if (!state.settings.autoplayFolderOnClick) {
        return;
    }
    const int position = aura::folder_autoplay::FirstAudioRowPosition(
        visibleRows.size(),
        [&entries, &visibleRows](std::size_t i) -> const FileEntry& {
            return entries[(size_t)visibleRows[i]];
        },
        [](const FileEntry& entry) {
            return !entry.isDirectory && !entry.fullPath.empty() &&
                   FileBrowser::isAudioFile(entry.extension);
        });
    if (position < 0) {
        return;
    }
    const int entryIndex = visibleRows[(size_t)position];
    if (entryIndex < 0 || entryIndex >= (int)entries.size()) {
        return;
    }
    const FileEntry& entry = entries[(size_t)entryIndex];
    BeginBrowserPathAudition(state, entry, true);
    MarkFilePlayed(state, entry.fullPath, 0, false);
}

std::string BuildBrowserSelectedAudioPaths(AppState& state) {
    const auto& entries = state.fileBrowser.activeEntries();
    std::string allPaths;
    auto appendPath = [&](int idx) {
        if (idx < 0 || idx >= (int)entries.size()) {
            return;
        }
        const FileEntry& entry = entries[idx];
        if (entry.isDirectory || entry.fullPath.empty()) {
            return;
        }
        if (!allPaths.empty()) allPaths += "\n";
        allPaths += entry.fullPath;
    };
    if (!state.browserSelectedIndicesSet.empty()) {
        for (int idx : state.browserSelectedIndicesSet) {
            appendPath(idx);
        }
    } else {
        appendPath(state.fileBrowser.getSelectedIndex());
        if (allPaths.empty()) {
            appendPath(state.browserLastClickedIndex);
        }
    }
    return allPaths;
}

void MoveBrowserAudioListSelectionByArrow(AppState& state,
                                                 const std::vector<FileEntry>& entries,
                                                 const std::vector<int>& filteredRows,
                                                 int direction) {
    if (filteredRows.empty() || direction == 0) {
        return;
    }

    int currentEntry = state.fileBrowser.getSelectedIndex();
    if (currentEntry < 0) {
        currentEntry = state.browserLastClickedIndex;
    }

    int currentVisible = -1;
    for (int i = 0; i < (int)filteredRows.size(); ++i) {
        if (filteredRows[i] == currentEntry) {
            currentVisible = i;
            break;
        }
    }

    int nextVisible = currentVisible;
    if (nextVisible < 0) {
        nextVisible = (direction > 0) ? -1 : (int)filteredRows.size();
    }
    nextVisible += direction;

    while (nextVisible >= 0 && nextVisible < (int)filteredRows.size()) {
        const int entryIndex = filteredRows[nextVisible];
        if (entryIndex < 0 || entryIndex >= (int)entries.size()) {
            nextVisible += direction;
            continue;
        }
        const FileEntry& entry = entries[entryIndex];
        if (entry.isDirectory) {
            nextVisible += direction;
            continue;
        }

        state.browserSelectedIndicesSet.clear();
        state.browserSelectedIndicesSet.insert(entryIndex);
        state.browserLastClickedIndex = entryIndex;
        state.fileBrowser.setSelectedIndex(entryIndex);
        state.browserLocateAnchorPath = entry.fullPath;
        BeginBrowserPathAudition(state, entry, state.settings.autoplayOnSelect);
        if (state.settings.autoplayOnSelect) {
            MarkFilePlayed(state, entry.fullPath, 0, false);
        }
        return;
    }
}

// Navigate file browser to the given audio file: switch to Browser view,
// navigate folder tree, select file, and begin playback.
void OpenFileInFileBrowser(AppState& state, const std::string& filePath) {
    std::string parentDir;
    try {
        parentDir = PathToUtf8Main(Utf8ToPathMain(filePath).parent_path());
    } catch (...) {
        parentDir = filePath;
    }

    // Switch to file browser view.
    state.viewMode = ViewMode::Browser;

    // Navigate folder tree to parent directory and populate the file list.
    NavigateBrowserToFolder(state, parentDir, BrowserScope::CurrentDir);

    // Select the specific file in the list (may return -1 if not yet loaded).
    int idx = state.fileBrowser.selectByPath(filePath);
    state.browserSelectedIndicesSet.clear();
    state.browserLastClickedIndex = -1;
    state.browserSortPath.clear();
    if (idx >= 0) {
        state.browserSelectedIndicesSet.insert(idx);
        state.browserLastClickedIndex = idx;
    }

    // Flash the file entry and show source label.
    state.browserLocateAnchorPath = filePath;
    state.browserLocateSourceLabel = std::string(L(Cover_FromCmdLine)) +
        PathToUtf8Main(Utf8ToPathMain(filePath).filename());
    state.browserLocateSourceUntilMs = ImGui::GetTime() * 1000.0 + 5000.0;

    state.syncToTab();

    // Begin playback immediately.
    FileEntry openedFile;
    openedFile.isDirectory = false;
    openedFile.fullPath = filePath;
    BeginBrowserPathAudition(state, openedFile, true);

    AppendDiagLogF(L"OpenFileInFileBrowser: %hs", filePath.c_str());
}
