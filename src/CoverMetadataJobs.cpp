// 封面和元数据的批处理：批量粘贴/删除封面、把元数据写回原文件（写前确认）、重建整库封面。
// 函数体从 main.cpp 原样搬来；入口说明见 CoverMetadataJobs.h。

#include "CoverMetadataJobs.h"

#include "AppState.h"
#include "CoverBatchOperationWorkflow.h"
#include "CoverModule.h"
#include "CoverRebuildBatchCommitWorkflow.h"
#include "CoverRebuildLifecycleWorkflow.h"
#include "CoverRebuildRecordProcessor.h"
#include "CoverWallRefreshStateAdapter.h"
#include "Database.h"
#include "EmbedMetadataBatchRuntime.h"
#include "Localization.h"
#include "MainPathText.h"
#include "MetadataWriter.h"
#include "MissingRecordsCleanup.h"
#include "OriginalAudioWriteConfirmGate.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"

#include "imgui.h"

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <future>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

static int64_t PathMtimeUnixSecondsMain(const fs::path& p) {
    try {
        return Platform::FileSystem::LastWriteTimeUnixSeconds(PathToUtf8Main(p));
    } catch (...) { return 0; }
}

// 批量封面操作：每帧处理若干个文件（避免卡顿）
void StartCoverBatchPaste(AppState& state, const std::vector<std::string>& targets) {
    state.coverBatchActive = true;
    state.coverBatchIsPaste = true;
    state.coverBatchTargets = targets;
    state.coverBatchTotal = (int)targets.size();
    state.coverBatchProgress = 0;
    state.coverBatchSucceeded.clear();
    state.coverBatchLabel = L(Ctx_PasteCover);
}

void StartCoverBatchDelete(AppState& state, const std::vector<std::string>& targets) {
    state.coverBatchActive = true;
    state.coverBatchIsPaste = false;
    state.coverBatchTargets = targets;
    state.coverBatchTotal = (int)targets.size();
    state.coverBatchProgress = 0;
    state.coverBatchSucceeded.clear();
    state.coverBatchLabel = L(Ctx_DeleteCover);
}

class AppCoverBatchOperationPort final
    : public aura::cover_batch::CoverBatchPersistencePort,
      public aura::cover_batch::CoverBatchViewPort,
      public aura::cover_batch::CoverBatchStatePort {
public:
    explicit AppCoverBatchOperationPort(AppState& state) : state_(state) {}

    bool hasCoverThumb(const std::string& key) override {
        return state_.database.hasCoverThumb(key);
    }
    void saveCoverThumb(const std::string& key,
                        const std::vector<std::uint8_t>& data,
                        const std::string& mime) override {
        state_.database.saveCoverThumb(key, data, mime);
    }
    void assignEmbeddedCoverByPaths(const std::vector<std::string>& paths,
                                    const std::string& key,
                                    std::int64_t timestamp) override {
        state_.database.assignEmbeddedCoverByPaths(paths, key, timestamp);
    }
    void clearCoverByPaths(const std::vector<std::string>& paths) override {
        state_.database.clearCoverByPaths(paths);
    }
    std::int64_t currentUnixTime() override {
        return static_cast<std::int64_t>(std::time(nullptr));
    }

    void applyVisibleRows(const std::vector<std::string>& paths,
                          bool paste,
                          const std::string& key) override {
        const std::unordered_set<std::string> targetSet(paths.begin(), paths.end());
        for (auto& record : state_.searchResults) {
            if (!targetSet.count(record.filePath)) continue;
            record.hasCover = paste;
            record.embeddedCoverKey = paste ? key : std::string();
            record.folderCoverKey.clear();
            record.coverSuppressed = !paste;
        }
    }
    void invalidateFileCoverCaches(
        const std::vector<std::string>& paths) override {
        CoverModule::InvalidateFileCoverCaches(paths);
    }
    void clearFolderCoverNegativeCache() override {
        CoverModule::ClearFolderCoverNegativeCache();
    }
    void requestCoverWallRefresh() override {
        aura::cover_wall::RequestDatabaseInvalidation(state_);
    }
    void syncToTab() override { state_.syncToTab(); }

    void finishBatch(int total) override {
        state_.coverBatchProgress = total;
        state_.coverBatchActive = false;
        state_.coverBatchTargets.clear();
        state_.coverBatchSucceeded.clear();
    }

private:
    AppState& state_;
};

void PumpCoverBatchOperation(AppState& state) {
    AppCoverBatchOperationPort port(state);
    aura::cover_batch::PumpCoverBatchOperation(
        {state.coverBatchActive,
         state.coverBatchIsPaste,
         state.coverBatchProgress,
         state.coverBatchTotal,
         state.coverBatchTargets,
         state.coverClipboardData,
         state.coverClipboardMimeType},
        port, port, port);
}

// Explicit physical embedding for workflows that require file mutation.
static void StartEmbedMetadataBatch(AppState& state, const std::vector<AudioRecord>& targets) {
    if (targets.empty()) return;
    state.embedBatchActive = true;
    state.embedBatchTargets = targets;
    state.embedBatchTotal = (int)targets.size();
    state.embedBatchProgress = 0;
}

void ClearPendingOriginalAudioWrite(AppState& state) {
    const bool clearImport =
        state.pendingOriginalAudioWriteKind ==
        AppState::OriginalAudioWritePendingKind::ImportCover;
    state.pendingOriginalAudioWriteKind = AppState::OriginalAudioWritePendingKind::None;
    state.pendingOriginalAudioWriteRecords.clear();
    state.pendingOriginalAudioWritePaths.clear();
    state.pendingOriginalAudioWriteImageData.clear();
    state.pendingOriginalAudioWriteMimeType.clear();
    state.showOriginalAudioWriteConfirm = false;
    if (clearImport) {
        state.coverImportIds.clear();
        state.coverImportPaths.clear();
    }
}

static void ApplyPendingOriginalAudioWriteUnlocked(AppState& state) {
    using Kind = AppState::OriginalAudioWritePendingKind;
    if (state.pendingOriginalAudioWriteKind == Kind::EmbedBatch) {
        StartEmbedMetadataBatch(state, state.pendingOriginalAudioWriteRecords);
    } else if (state.pendingOriginalAudioWriteKind == Kind::ImportCover) {
        std::vector<std::string> succeeded;
        succeeded.reserve(state.pendingOriginalAudioWritePaths.size());
        for (const auto& path : state.pendingOriginalAudioWritePaths) {
            if (Platform::FileSystem::IsNetworkPath(path)) {
                state.loadErrorToast = L(Write_BlockedNetworkLibrary);
                state.loadErrorToastUntil = ImGui::GetTime() + 5.0;
                continue;
            }
            if (MetadataWriter::writeAlbumArt(
                    path,
                    state.pendingOriginalAudioWriteImageData,
                    state.pendingOriginalAudioWriteMimeType)) {
                succeeded.push_back(path);
            }
        }
        if (!succeeded.empty()) {
            for (auto& record : state.searchResults) {
                for (const auto& path : succeeded) {
                    if (record.filePath == path) {
                        record.hasCover = true;
                        record.embeddedCoverKey.clear();
                        record.folderCoverKey.clear();
                        record.coverSuppressed = false;
                        break;
                    }
                }
            }
            state.database.assignEmbeddedCoverByPaths(succeeded, "", 0);
        }
        CoverModule::InvalidateFileCoverCaches(succeeded);
    }
    ClearPendingOriginalAudioWrite(state);
}

void ApplyPendingOriginalAudioWrite(AppState& state) {
    using aura::metadata::EvaluateOriginalAudioWriteConfirm;
    using aura::metadata::OriginalAudioWriteConfirmRequest;
    using aura::metadata::TryInvokeOriginalAudioWrite;
    const OriginalAudioWriteConfirmRequest request{
        state.settings.suppressConfirmDialogs, true, false};
    (void)EvaluateOriginalAudioWriteConfirm(request);
    TryInvokeOriginalAudioWrite(request, [&state]() {
        ApplyPendingOriginalAudioWriteUnlocked(state);
    });
}

void RequestOriginalAudioWriteConfirm(AppState& state) {
    using aura::metadata::EvaluateOriginalAudioWriteConfirm;
    using aura::metadata::OriginalAudioWriteConfirmRequest;
    using aura::metadata::ShouldWriteOriginalAudio;
    using aura::metadata::TryInvokeOriginalAudioWrite;
    const OriginalAudioWriteConfirmRequest request{
        state.settings.suppressConfirmDialogs, false, false};
    const auto decision = EvaluateOriginalAudioWriteConfirm(request);
    if (ShouldWriteOriginalAudio(decision)) {
        TryInvokeOriginalAudioWrite(request, [&state]() {
            ApplyPendingOriginalAudioWriteUnlocked(state);
        });
        return;
    }
    state.showOriginalAudioWriteConfirm = true;
}

class AppEmbedMetadataBatchPorts final
    : public aura::metadata::EmbedMetadataBatchStatePort,
      public aura::metadata::EmbedMetadataTaskPort {
public:
    explicit AppEmbedMetadataBatchPorts(AppState& state) : state_(state) {}

    bool active() const override { return state_.embedBatchActive; }
    int progress() const override { return state_.embedBatchProgress; }
    int total() const override { return state_.embedBatchTotal; }

    aura::metadata::EmbedMetadataTask currentTask() const override {
        const AudioRecord& record =
            state_.embedBatchTargets[state_.embedBatchProgress];
        return {
            record.filePath,
            record.embeddedCoverKey.empty() ? record.folderCoverKey
                                            : record.embeddedCoverKey,
            record.folderCoverSrcPath,
        };
    }

    void advance() override { ++state_.embedBatchProgress; }

    void finish() override {
        state_.embedBatchActive = false;
        state_.embedBatchTargets.clear();
    }

    std::future<bool> launch(aura::metadata::EmbedMetadataTask task) override {
        if (Platform::FileSystem::IsNetworkPath(task.path)) {
            state_.loadErrorToast = L(Write_BlockedNetworkLibrary);
            state_.loadErrorToastUntil = ImGui::GetTime() + 5.0;
            std::promise<bool> ready;
            ready.set_value(false);
            return ready.get_future();
        }
        return std::async(
            std::launch::async,
            [path = std::move(task.path),
             targetKey = std::move(task.targetKey),
             folderSrcPath = std::move(task.folderSourcePath),
             db = &state_.database]() -> bool {
            std::vector<uint8_t> coverData;
            std::string mimeType;

            // 1) 优先按 key 读取持久化 thumb
            if (!targetKey.empty()) {
                db->getCoverThumb(targetKey, coverData, mimeType);
            }

            // 2) thumb miss，再按数据库缓存的真实 src_path 读物理图
            if (coverData.empty() && !folderSrcPath.empty()) {
                MetadataWriter::loadImageFile(folderSrcPath, coverData, mimeType);
            }


            // 3) 有图则写入，没有则移除
            if (!coverData.empty()) {
                return MetadataWriter::writeAlbumArt(path, coverData, mimeType);
            } else {
                return MetadataWriter::removeAlbumArt(path);
            }
            });
    }

private:
    AppState& state_;
};

void PumpEmbedMetadataBatch(AppState& state) {
    static aura::metadata::EmbedMetadataBatchRuntime runtime;
    AppEmbedMetadataBatchPorts ports(state);
    runtime.pump(ports, ports);
}

// 重建当前数据库所有封面（流式分批处理，支持百万级文件）
static const int COVER_REBUILD_BATCH_SIZE = 5000;   // 每批从 DB 读 5000 条
static const int COVER_REBUILD_PER_FRAME = 2000;   // 每帧处理 2000 条（文件夹级去重后几乎纯内存操作）

void StartCoverRebuild(AppState& state) {
    if (state.coverRebuildActive) return;
#ifdef __APPLE__
    if (IsMissingRecordsCleanupActive(state)) return;
#endif

    // 只获取总数，不加载数据
    state.coverRebuildTotal = state.database.getFileCount();
    state.coverRebuildProgress = 0;
    state.coverRebuildFound = 0;
    state.coverRebuildCancel = false;
    state.coverRebuildOffset = 0;
    state.coverRebuildBatch.clear();
    state.coverRebuildBatchIdx = 0;
    state.coverRebuildFolderCache.clear();
    state.coverRebuildActive = true;

    // 不再清空封面缓存——改为渐进式覆盖，中途取消也不会导致全库无封面
    // CoverModule::ClearAllCoverCaches();  // 移除：这是取消后极卡的根因
}

class AppCoverRebuildFolderLookupPort final
    : public aura::cover_rebuild::CoverRebuildFolderLookupPort {
public:
    AppCoverRebuildFolderLookupPort(AppState& state, int& diskIoThisFrame)
        : state_(state), diskIoThisFrame_(diskIoThisFrame) {}

    aura::cover_rebuild::FolderCoverResolution resolve(
        const std::string& folderPath) override {
        auto it = state_.coverRebuildFolderCache.find(folderPath);
        if (it != state_.coverRebuildFolderCache.end()) {
            return {it->second, {}, 0, false};
        }
        if (diskIoThisFrame_ >= 20) return {{}, {}, 0, true};
        ++diskIoThisFrame_;

        std::string fastKey;
        std::string fastPath;
        std::string folderKey;
        std::string folderSrcPath;
        if (CoverModule::TryGetFolderCoverKeyFast(folderPath, fastKey, &fastPath) &&
            !fastKey.empty() && !fastPath.empty()) {
            folderKey = CoverModule::NormalizeCoverKeyByVisualIdentity(fastPath);
            folderSrcPath = fastPath;
        } else if (!folderPath.empty()) {
            std::string coverPath;
            if (CoverModule::GetFolderCoverImagePath(folderPath, coverPath, true) &&
                !coverPath.empty()) {
                folderKey = CoverModule::NormalizeCoverKeyByVisualIdentity(coverPath);
                folderSrcPath = coverPath;
            }
        }
        state_.coverRebuildFolderCache[folderPath] = folderKey;

        std::int64_t mtime = 0;
        if (!folderSrcPath.empty()) {
            mtime = PathMtimeUnixSecondsMain(Utf8ToPathMain(folderSrcPath));
        }
        return {folderKey, folderSrcPath, mtime, false};
    }

private:
    AppState& state_;
    int& diskIoThisFrame_;
};

class AppCoverRebuildLifecyclePorts final
    : public aura::cover_rebuild::CoverRebuildLifecycleStatePort,
      public aura::cover_rebuild::CoverRebuildLifecycleEffectsPort {
public:
    explicit AppCoverRebuildLifecyclePorts(AppState& state) : state_(state) {}
    void cancelBatch() override {
        state_.coverRebuildActive = false;
        state_.coverRebuildBatch.clear();
        state_.coverRebuildFolderCache.clear();
    }
    void completeBatch() override {
        state_.coverRebuildActive = false;
        state_.coverRebuildFolderCache.clear();
    }
    void clearFacets() override {
        state_.currentCoverFacets.clear();
        state_.currentPathFacets.clear();
    }
    void setPreferDeferredCount() override {
        state_.preferDeferredCountForNextRefresh = true;
    }
    void switchToCoverTab() override {
        state_.switchToCoverTabAfterRebuild = true;
    }
    void forceCoverWallReload() override { ForceCoverWallReload(state_); }
    void refreshSearchResults() override { RefreshSearchResults(state_, true); }
    void syncCoverRegistry() override { state_.database.syncCoverRegistry(); }

private:
    AppState& state_;
};

class AppCoverRebuildBatchPersistencePort final
    : public aura::cover_rebuild::CoverRebuildBatchPersistencePort {
public:
    explicit AppCoverRebuildBatchPersistencePort(AppState& state)
        : state_(state) {}
    void setHasCover(const std::vector<std::string>& paths) override {
        state_.database.updateHasCoverByPathsBatch(paths, true);
    }
    void clearHasCover(const std::vector<std::string>& paths) override {
        state_.database.updateHasCoverByPathsBatch(paths, false);
    }
    void updateCoverKeyCache(
        const std::vector<aura::cover_rebuild::CoverRebuildBatchCacheUpdate>& updates) override {
        std::vector<CoverKeyCacheUpdate> dbUpdates;
        dbUpdates.reserve(updates.size());
        for (const auto& update : updates) {
            CoverKeyCacheUpdate dbUpdate;
            dbUpdate.filePath = update.filePath;
            dbUpdate.updateFolder = true;
            dbUpdate.folderCoverKey = update.folderCoverKey;
            dbUpdate.folderCoverSrcPath = update.folderCoverSrcPath;
            dbUpdate.folderCoverSrcMtime = update.folderCoverSrcMtime;
            dbUpdates.push_back(std::move(dbUpdate));
        }
        state_.database.updateCoverKeyCacheBatch(dbUpdates);
    }

private:
    AppState& state_;
};

void PumpCoverRebuild(AppState& state) {
    if (!state.coverRebuildActive) return;
    AppCoverRebuildLifecyclePorts lifecyclePorts(state);
    if (aura::cover_rebuild::ResolveCoverRebuildLifecycle(
            {state.coverRebuildCancel, false, false}, lifecyclePorts,
            lifecyclePorts)) return;
    // 如果当前批次处理完了，加载下一批
    if (state.coverRebuildBatchIdx >= (int)state.coverRebuildBatch.size()) {
        state.coverRebuildBatch = state.database.getAllFiles(COVER_REBUILD_BATCH_SIZE, state.coverRebuildOffset);
        state.coverRebuildBatchIdx = 0;
        if (state.coverRebuildBatch.empty()) {
            if (aura::cover_rebuild::ResolveCoverRebuildLifecycle(
                    {false, true, state.database.isCoverRegistryStale()},
                    lifecyclePorts, lifecyclePorts)) return;
        }
    }

    // 每帧处理若干条 — 文件夹级去重让大部分查询命中缓存
    // Fix #6: static + clear() 复用，避免每帧 2000 次 string 构造/析构的堆抖动
    static std::vector<CoverKeyCacheUpdate> dbUpdates;
    static std::vector<std::string> setHasCover;
    static std::vector<std::string> clearHasCover;
    dbUpdates.clear();
    setHasCover.clear();
    clearHasCover.clear();

    // 限制每帧磁盘 I/O 次数（缓存未命中的文件夹需要真正的磁盘读取）
    // 缓存命中后是纯内存操作，不受此限制，因此 2000/frame 的吞吐量仍可保持
    int diskIoThisFrame = 0;
    constexpr int kMaxDiskIoPerFrame = 20;

    for (int n = 0; n < COVER_REBUILD_PER_FRAME && state.coverRebuildBatchIdx < (int)state.coverRebuildBatch.size(); n++) {
        const auto& record = state.coverRebuildBatch[state.coverRebuildBatchIdx];
        state.coverRebuildBatchIdx++;
        state.coverRebuildOffset++;
        state.coverRebuildProgress++;

// Fix #1: 先检查嵌入封面（embedded cover），再查文件夹封面
        AppCoverRebuildFolderLookupPort lookup(state, diskIoThisFrame);
        const auto result = aura::cover_rebuild::ProcessCoverRebuildRecord(
            {record.filePath, record.folderPath, record.embeddedCoverKey,
             record.hasCover},
            lookup);
        if (result.budgetExhausted) break;
        state.coverRebuildFound += result.foundDelta;
        if (result.setHasCover) {
            setHasCover.push_back(record.filePath);
        } else if (result.clearHasCover) {
            clearHasCover.push_back(record.filePath);
        }
        if (result.folderUpdate.has_value()) {
            CoverKeyCacheUpdate upd;
            upd.filePath = result.folderUpdate->filePath;
            upd.updateFolder = true;
            upd.folderCoverKey = result.folderUpdate->folderCoverKey;
            upd.folderCoverSrcPath = result.folderUpdate->folderCoverSrcPath;
            upd.folderCoverSrcMtime = result.folderUpdate->folderCoverSrcMtime;
            dbUpdates.push_back(std::move(upd));
        }
    }

    AppCoverRebuildBatchPersistencePort persistence(state);
    std::vector<aura::cover_rebuild::CoverRebuildBatchCacheUpdate> cacheUpdates;
    cacheUpdates.reserve(dbUpdates.size());
    for (const auto& update : dbUpdates) {
        cacheUpdates.push_back({update.filePath, update.folderCoverKey,
                                update.folderCoverSrcPath,
                                update.folderCoverSrcMtime});
    }
    aura::cover_rebuild::CommitCoverRebuildBatch(
        {std::move(setHasCover), std::move(clearHasCover),
         std::move(cacheUpdates)},
        persistence);
}
