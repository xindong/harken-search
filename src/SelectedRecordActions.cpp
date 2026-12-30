// 对选中记录的操作：重新读取文件信息、只从库里移除、连同磁盘文件一起删除、改文件名。
// 函数体从 main.cpp 原样搬来；入口说明见 SelectedRecordActions.h。

#include "SelectedRecordActions.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "CoverWallRefreshStateAdapter.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "Localization.h"
#include "MetadataReader.h"
#include "RecordRemovalWorkflow.h"
#include "RecordRenameWorkflow.h"
#include "SelectedRecordRescanWorkflow.h"
#include "UIRenderer.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"

#include "imgui.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <excpt.h>
#endif

static aura::record_rescan::SelectedRecordRescanItem MakeSelectedRecordRescanItem(
    const AudioRecord& record,
    std::size_t sourceIndex) {
    aura::record_rescan::SelectedRecordRescanItem item;
    item.sourceIndex = sourceIndex;
    item.filePath = record.filePath;
    item.title = record.title;
    item.artist = record.artist;
    item.album = record.album;
    item.description = record.description;
    item.category = record.category;
    item.keywords = record.keywords;
    item.extendedMetadata = record.meta;
    item.sampleRate = record.sampleRate;
    item.channels = record.channels;
    item.totalFrames = record.totalFrames;
    item.durationSeconds = record.durationSeconds;
    return item;
}

class AppSelectedRecordRescanOperationPort final
    : public aura::record_rescan::SelectedRecordRescanOperationPort {
public:
    AppSelectedRecordRescanOperationPort(
        AppState& state,
        const std::vector<AudioRecord>& records)
        : state_(state), records_(records) {}

    aura::record_rescan::SelectedRecordRescanFileFacts observeFile(
        const std::string& filePath) override {
        const auto info = Platform::FileSystem::ProbeRegularFile(filePath);
        return {info.isRegularFile, info.sizeAvailable, info.sizeBytes};
    }

    bool readMetadata(
        const std::string& filePath,
        aura::record_rescan::SelectedRecordRescanMetadata& out) override {
        AudioMetadata metadata;
        const bool foundMetadata = MetadataReader::readMetadata(filePath, metadata);
        if (!foundMetadata && !metadata.customTextTagsRead) return false;
        out.title = metadata.title;
        out.artist = metadata.artist;
        out.album = metadata.album;
        out.description = metadata.description;
        out.category = metadata.category;
        out.genre = metadata.genre;
        out.keywords = metadata.keywords;
        out.comment = metadata.comment;
        PopulateExtendedMeta(out.extendedMetadata, metadata);
        if (metadata.customTextTagsRead) out.id3TextTags = std::move(metadata.customTextTags);
        return true;
    }

    bool wasDecoderInitFailure(const std::string& filePath) override {
        WaveformCacheState previous;
        return state_.database.getWaveformCacheStateByPath(filePath, previous) &&
               previous.status == "failed" &&
               previous.errorCode == "decoder_init_failed";
    }

    bool probeAudio(
        const std::string& filePath,
        aura::record_rescan::SelectedRecordRescanAudioFacts& facts) override {
        return state_.database.probeAudioFileInfo(
            filePath,
            facts.sampleRate,
            facts.channels,
            facts.totalFrames,
            facts.durationSeconds);
    }

    std::int64_t lastWriteTimeUnixSeconds(
        const std::string& filePath) override {
        return Platform::FileSystem::LastWriteTimeUnixSeconds(filePath);
    }

    std::int64_t nowUnixSeconds() override {
        return static_cast<std::int64_t>(std::time(nullptr));
    }

    bool updateRecord(
        const aura::record_rescan::SelectedRecordRescanItem& item,
        const aura::record_rescan::SelectedRecordRescanUpdate& update) override {
        if (item.sourceIndex >= records_.size()) return false;
        AudioRecord record = records_[item.sourceIndex];
        record.title = update.title;
        record.artist = update.artist;
        record.album = update.album;
        record.description = update.description;
        record.category = update.category;
        record.keywords = update.keywords;
        record.meta = update.extendedMetadata;
        if (update.rereadId3TextTags) {
            record.id3TextTags = *update.rereadId3TextTags;
            record.id3TextTagsRead = true;
        }
        record.sampleRate = update.sampleRate;
        record.channels = update.channels;
        record.totalFrames = update.totalFrames;
        record.durationSeconds = update.durationSeconds;
        record.fileSize = static_cast<int64_t>(update.fileSize);
        record.fileMtime = update.fileMtime;
        record.lastIndexed = update.lastIndexed;
        return state_.database.updateFile(record);
    }

    void clearWaveformCache(const std::string& filePath) override {
        state_.database.clearWaveformCacheByPath(filePath);
    }

private:
    AppState& state_;
    const std::vector<AudioRecord>& records_;
};

#ifdef _WIN32
static int ProcessSelectedRecordRescanSEH(
    const aura::record_rescan::SelectedRecordRescanItem& item,
    aura::record_rescan::SelectedRecordRescanOperationPort& port) {
    __try {
        return static_cast<int>(aura::record_rescan::RescanSelectedRecord(item, port));
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
#endif

class AppSelectedRecordRescanBatchPort final
    : public aura::record_rescan::SelectedRecordRescanBatchPort {
public:
    AppSelectedRecordRescanBatchPort(
        AppState& state,
        aura::record_rescan::SelectedRecordRescanOperationPort& operation)
        : state_(state), operation_(operation) {}

    bool beginTransaction() override {
        return state_.database.beginTransaction();
    }

    aura::record_rescan::SelectedRecordRescanItemResult processProtected(
        const aura::record_rescan::SelectedRecordRescanItem& item) override {
#ifdef _WIN32
        const int result = ProcessSelectedRecordRescanSEH(item, operation_);
        if (result < 0) {
            DiagnosticsLogger::instance().logAction(
                "Rescan.FileCrash",
                (item.filePath + " | SEH exception caught").c_str());
            return aura::record_rescan::SelectedRecordRescanItemResult::Failed;
        }
        return static_cast<aura::record_rescan::SelectedRecordRescanItemResult>(result);
#else
        try {
            return aura::record_rescan::RescanSelectedRecord(item, operation_);
        } catch (...) {
            return aura::record_rescan::SelectedRecordRescanItemResult::Failed;
        }
#endif
    }

    bool commitTransaction() override {
        const bool committed = state_.database.commitTransaction();
        if (!committed) state_.database.rollbackTransaction();
        return committed;
    }

private:
    AppState& state_;
    aura::record_rescan::SelectedRecordRescanOperationPort& operation_;
};

void RescanSelectedFiles(AppState& state, const std::vector<AudioRecord>& records) {
    if (records.empty()) return;

    std::vector<aura::record_rescan::SelectedRecordRescanItem> items;
    items.reserve(records.size());
    for (std::size_t index = 0; index < records.size(); ++index) {
        items.push_back(MakeSelectedRecordRescanItem(records[index], index));
    }
    AppSelectedRecordRescanOperationPort operation(state, records);
    AppSelectedRecordRescanBatchPort batch(state, operation);
    const auto result = aura::record_rescan::RescanSelectedRecords(items, batch);

    if (result.updated > 0 || result.failed > 0) {
        std::string msg;
        if (result.updated > 0) {
            msg = std::to_string(result.updated) + u8" 个文件元数据已更新";
        }
        if (result.failed > 0) {
            if (!msg.empty()) msg += u8"，";
            msg += std::to_string(result.failed) + u8" 个失败";
        }
        state.loadErrorToast = msg;
        state.loadErrorToastUntil = ImGui::GetTime() + 4.0;
    }

    // Keep searchResults alive while the table row still references its record.
    // Clearing the vector inside the ImGui row loop would dangle that reference.
    // The asynchronous refresh replaces results after rendering completes.

    RefreshSearchResults(state, false);
}

// Remove records from database only
void RemoveRecordsFromDatabase(AppState& state, const std::vector<int64_t>& ids) {
    if (ids.empty()) return;

    aura::records::RemoveRecordsFromDatabase(state.database, ids);

    // 立即从当前 UI 列表中剔除，实现无感瞬间刷新
    state.searchResults.erase(std::remove_if(state.searchResults.begin(), state.searchResults.end(),
        [&ids](const AudioRecord& r) {
            return std::find(ids.begin(), ids.end(), r.id) != ids.end();
        }), state.searchResults.end());

    // 触发 UI 层面的强制刷新
    aura::cover_wall::RequestDatabaseInvalidation(state);
    state.currentCoverFacets.clear();

    // 若正在播放的文件被移除，停止播放
    if (std::find(ids.begin(), ids.end(), state.currentFileId) != ids.end()) {
        state.audioEngine.stop();
        state.currentFileId = -1;
    }

    // Refresh
    state.setFolderHierarchy(state.database.getFolderHierarchy(state.settings.folderTreePathMode), state.currentDbPathUtf8);
    RefreshSearchResults(state, true);
    state.selectedResultIndex = -1;
}

// Delete files from file system and remove from database
void DeleteFilesFromSystem(AppState& state, const std::vector<int64_t>& ids, const std::vector<std::string>& paths) {
    if (ids.empty() || paths.empty()) return;

    const aura::records::FileDeletionOutcome outcome =
        aura::records::DeleteFilesFromSystem(
        state.database, state.audioEngine, ids, paths);

    // Report any failures via the loadErrorToast
    if (!outcome.filesystemFailures.empty()) {
        { char rmb[256]; std::snprintf(rmb, sizeof(rmb), L(Fs_DeleteFilesBlockedFmt),
                      std::to_string(outcome.filesystemFailures.size()).c_str()); state.loadErrorToast = rmb; }
        state.loadErrorToastUntil = ImGui::GetTime() + 5.0;
    }

    // 立即从当前 UI 列表中剔除
    state.searchResults.erase(std::remove_if(state.searchResults.begin(), state.searchResults.end(),
        [&ids](const AudioRecord& r) {
            return std::find(ids.begin(), ids.end(), r.id) != ids.end();
        }), state.searchResults.end());

    // 触发 UI 层面的强制刷新
    aura::cover_wall::RequestDatabaseInvalidation(state);
    state.currentCoverFacets.clear();

    // 若正在播放的文件被删除，确保 currentFileId 已清空（unload 已在上方处理）
    if (std::find(ids.begin(), ids.end(), state.currentFileId) != ids.end())
        state.currentFileId = -1;

    // Refresh — use resetPagination=false to preserve scroll; in-place erase already removed items
    state.setFolderHierarchy(state.database.getFolderHierarchy(state.settings.folderTreePathMode), state.currentDbPathUtf8);
    RefreshSearchResults(state, false);
    state.selectedResultIndex = -1;
}

// Rename file on disk and update database
bool RenameFileOnDisk(AppState& state,
                      int64_t recordId,
                      const std::string& oldPath,
                      const std::string& newFileName) {
    (void)recordId;

    const aura::records::RecordRenameOutcome outcome =
        aura::records::RenameFileAndDatabase(
        state.database, state.audioEngine, oldPath, newFileName);
    if (!outcome.success) return false;

    try {
        auto it = state.waveformCache.find(oldPath);
        if (it != state.waveformCache.end()) {
            WaveformData data = std::move(it->second);
            state.waveformCache.erase(it);
            state.waveformCache[outcome.newPath] = std::move(data);
        }

        // Update the renamed entry in-place so the user doesn't lose
        // their scroll position or selection. Full refresh is deferred
        // until the next natural trigger (filter change, etc.).
        for (auto& r : state.searchResults) {
            if (r.filePath == oldPath) {
                r.filePath = outcome.newPath;
                r.fileName = newFileName;
                break;
            }
        }

        // Reload the renamed file if it was playing before
        if (outcome.reloadRenamedAudio) {
            state.audioEngine.loadFileAsync(outcome.newPath);
        }

        return true;
    } catch (...) {
        // Rename failed — if we had unloaded the file, reload from original path
        if (!state.audioEngine.isLoaded()) {
            state.audioEngine.loadFileAsync(oldPath);
        }
        return false;
    }
}
