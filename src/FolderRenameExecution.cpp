// 按预览结果批量重命名文件夹：磁盘和数据库一起改，中途失败就全部退回。
// 函数体从 main.cpp 原样搬来；入口说明见 FolderRenameExecution.h。

#include "FolderRenameExecution.h"

#include "AppState.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "Localization.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

void ExecuteFolderRename(AppState& state) {
    struct AppliedOp {
        std::string oldPathUtf8;
        std::string newPathUtf8;
    };

    std::vector<FolderRenameOp*> ops;
    ops.reserve(state.folderRenamePreview.size());
    for (auto& op : state.folderRenamePreview) {
        if (op.status == u8"OK" && op.willRename) {
            ops.push_back(&op);
        }
    }

    std::sort(ops.begin(), ops.end(), [](const FolderRenameOp* a, const FolderRenameOp* b) {
        return a->oldPathUtf8.size() > b->oldPathUtf8.size();
    });

    int success = 0, failed = 0;
    std::vector<AppliedOp> applied;
    applied.reserve(ops.size());

    bool txStarted = state.database.beginTransaction();
    if (!txStarted) {
        state.folderRenameLog = L(FolderExec_TxnFailed);
        return;
    }

    for (auto* op : ops) {
        try {
            state.database.noteExpectedFolderRename(op->oldPathUtf8, op->newPathUtf8);
            std::string renameError;
            if (!Platform::FileSystem::Rename(op->oldPathUtf8, op->newPathUtf8, &renameError)) {
                throw std::runtime_error(renameError.empty() ? "rename failed" : renameError);
            }

            applied.push_back({ op->oldPathUtf8, op->newPathUtf8 });

            if (!state.database.updatePathPrefix(op->oldPathUtf8, op->newPathUtf8)) {
                throw std::runtime_error("updatePathPrefix failed");
            }

            op->status = L(RenStatus_Done);
            success++;
        } catch (...) {
            op->status = L(FolderExec_RenameFailed);
            failed++;
            break;
        }
    }

    if (failed == 0) {
        state.database.commitTransaction();
    } else {
        state.database.rollbackTransaction();

        for (auto it = applied.rbegin(); it != applied.rend(); ++it) {
            try {
                state.database.noteExpectedFolderRename(it->newPathUtf8, it->oldPathUtf8);
                std::string rollbackError;
                if (!Platform::FileSystem::Rename(it->newPathUtf8, it->oldPathUtf8, &rollbackError)) {
                    throw std::runtime_error(rollbackError.empty() ? "rollback rename failed" : rollbackError);
                }
            } catch (...) {
                DIAG_ACTION_FMT("Rename", "Folder rollback failed: %s -> %s",
                                it->newPathUtf8.c_str(), it->oldPathUtf8.c_str());
            }
        }

        state.database.invalidateFacetQueryCache();
        state.database.clearFolderIndex();
    }

    char buf[256];
    snprintf(buf, sizeof(buf),
             L(FolderExec_ExecDone),
             success,
             failed,
             failed == 0 ? "" : L(FolderExec_RollbackNote));
    state.folderRenameLog = buf;

    state.setFolderHierarchy(state.database.getFolderHierarchy(state.settings.folderTreePathMode), state.currentDbPathUtf8);
    RefreshSearchResults(state, true);
}
