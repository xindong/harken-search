#include "DatabaseSwitchBlockingOperation.h"

#include "AsyncWorker.h"
#include "BackfillWorkerPool.h"
#include "CoverModule.h"
#include "Database.h"
#include "DatabasePackageReplacement.h"
#include "DiagnosticsLogger.h"
#include "SameFolderScanRuntime.h"

#ifdef __APPLE__
#include "sqlite3.h"
#include <cerrno>
#include <filesystem>
#include <unistd.h>
#endif

namespace aura::database_switch {
namespace {

#ifdef __APPLE__
bool IsWriteProtected(const std::filesystem::path& path) {
    return access(path.c_str(), W_OK) != 0 && (errno == EACCES || errno == EROFS);
}

bool RequiresReadOnlyOpen(const std::string& pathUtf8) {
    const auto path = std::filesystem::u8path(pathUtf8);
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return false;
    return IsWriteProtected(path) ||
        IsWriteProtected(path.has_parent_path() ? path.parent_path() : ".");
}
#endif

class ConcreteBlockingDatabaseSwitchEnvironment final
    : public BlockingDatabaseSwitchEnvironment {
public:
    ConcreteBlockingDatabaseSwitchEnvironment(
        std::thread& batchFeatureThread,
        aura::same_folder::SameFolderScanRuntime& sameFolderScanner,
        SearchWorker& searchWorker,
        WaveformWorker& waveformWorker,
        aura::BackfillWorkerPool& backfillWorkerPool,
        Database& database,
        const BlockingDatabaseSwitchRequest& request)
        : batchFeatureThread_(batchFeatureThread),
          sameFolderScanner_(sameFolderScanner),
          searchWorker_(searchWorker),
          waveformWorker_(waveformWorker),
          backfillWorkerPool_(backfillWorkerPool),
          database_(database), request_(request) {}

    void JoinBatchFeatures() override {
        if (batchFeatureThread_.joinable()) batchFeatureThread_.join();
    }

    void StopSameFolderScan() override { sameFolderScanner_.stop(); }
    void StopSearch() override { searchWorker_.stop(); }
    void StopWaveform() override { waveformWorker_.stop(); }
    void StopBackfill() override { backfillWorkerPool_.stop(); }
    void StopCovers() override { CoverModule::ShutdownCoverWallPrecache(); }
    void CloseDatabase() override { database_.close(); }

    bool OpenDatabase(const std::string& pathUtf8) override {
#ifdef __APPLE__
        if (!request_.createNew && RequiresReadOnlyOpen(pathUtf8)) {
            return database_.openReadOnly(pathUtf8);
        }
#endif
        if (request_.createNew &&
            !replacement_.Prepare(pathUtf8, request_.overwriteExisting)) {
            createError_ = replacement_.Error();
            return false;
        }
        return database_.open(pathUtf8, true,
#ifdef __APPLE__
            request_.deferUcsStartupRepair ? Database::UcsIndexOpenPolicy::DeferDirtyRepair
                                          : Database::UcsIndexOpenPolicy::Synchronous
#else
            Database::UcsIndexOpenPolicy::Synchronous
#endif
        );
    }

    void Finish(bool success) {
        if (!success && request_.errorOut) {
            *request_.errorOut = createError_.empty() ? database_.getLastError() : createError_;
        }
        if (!request_.createNew) return;
        if (success) {
            if (!replacement_.Commit()) {
                DIAG_SYSTEM_FMT("Database", "CreateDatabaseBackupRetained: path=%s error=%s",
                    replacement_.RecoveryDatabasePath().c_str(), replacement_.Error().c_str());
            }
            return;
        }
        database_.close();
        if (!replacement_.Rollback()) {
            if (request_.errorOut) *request_.errorOut += "; " + replacement_.Error();
            if (request_.replacingCurrent && request_.recoveryPathOut)
                *request_.recoveryPathOut = replacement_.RecoveryDatabasePath();
        }
    }

    bool SetWaveformCacheMode(int mode) override {
        return database_.setWaveformCacheMode(
            static_cast<WaveformCachePolicy::Mode>(mode));
    }

    int EnqueueStartupReconciliation() override {
#ifdef __APPLE__
        if (sqlite3_db_readonly(database_.db(), "main") == 1) return 0;
        if (database_.ucsIndexStartupState() == Database::UcsIndexStartupState::Pending) {
            DIAG_SYSTEM("Database", "SwitchDatabase AutoReconcile deferred: waiting for UCS startup repair");
            return 0;
        }
#endif
        return database_.enqueueStartupReconciliation();
    }

private:
    std::thread& batchFeatureThread_;
    aura::same_folder::SameFolderScanRuntime& sameFolderScanner_;
    SearchWorker& searchWorker_;
    WaveformWorker& waveformWorker_;
    aura::BackfillWorkerPool& backfillWorkerPool_;
    Database& database_;
    const BlockingDatabaseSwitchRequest& request_;
    DatabasePackageReplacement replacement_;
    std::string createError_;
};

} // namespace

bool RunBlockingDatabaseSwitchOperation(
    std::thread& batchFeatureThread,
    aura::same_folder::SameFolderScanRuntime& sameFolderScanner,
    SearchWorker& searchWorker,
    WaveformWorker& waveformWorker,
    aura::BackfillWorkerPool& backfillWorkerPool,
    Database& database,
    const BlockingDatabaseSwitchRequest& request) {
    ConcreteBlockingDatabaseSwitchEnvironment environment(
        batchFeatureThread,
        sameFolderScanner,
        searchWorker,
        waveformWorker,
        backfillWorkerPool,
        database, request);
    const bool success = RunBlockingDatabaseSwitchOperation(environment, request);
    environment.Finish(success);
    return success;
}

} // namespace aura::database_switch
