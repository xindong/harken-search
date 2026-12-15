#include "platform/external_ai_library_win32.h"

#ifndef _WIN32
#error The external AI catalog guard is Windows-only.
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace HarkenSearch::ExternalAiWin32 {
namespace fs = std::filesystem;

void HandleDeleter::operator()(void* handle) const noexcept {
    if (handle) CloseHandle(static_cast<HANDLE>(handle));
}

namespace {
constexpr DWORD ShareActiveCatalog = FILE_SHARE_READ | FILE_SHARE_WRITE;

Handle TakeHandle(HANDLE handle) noexcept {
    return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

std::optional<FILE_ID_INFO> DiskIdentity(HANDLE handle, bool directory) noexcept {
    FILE_ATTRIBUTE_TAG_INFO tag{};
    FILE_ID_INFO identity{};
    if (!handle || handle == INVALID_HANDLE_VALUE || GetFileType(handle) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof(tag)) ||
        (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE)) ||
        static_cast<bool>(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
        !GetFileInformationByHandleEx(handle, FileIdInfo, &identity, sizeof(identity))) {
        return std::nullopt;
    }
    return identity;
}

bool SameDiskObject(HANDLE left, HANDLE right, bool directory = false) noexcept {
    const auto first = DiskIdentity(left, directory);
    const auto second = DiskIdentity(right, directory);
    return first && second && first->VolumeSerialNumber == second->VolumeSerialNumber &&
        std::equal(std::begin(first->FileId.Identifier), std::end(first->FileId.Identifier),
                   std::begin(second->FileId.Identifier));
}

Handle GuardDiskPath(const fs::path& path, bool directory) {
    auto handle = TakeHandle(CreateFileW(path.c_str(), directory ? FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES : GENERIC_READ,
        directory ? FILE_SHARE_READ : ShareActiveCatalog, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr));
    return DiskIdentity(handle.get(), directory) ? std::move(handle) : Handle{};
}

bool HasLocalVolume(HANDLE handle) noexcept {
    return handle && handle != INVALID_HANDLE_VALUE &&
        GetFinalPathNameByHandleW(handle, nullptr, 0, VOLUME_NAME_GUID | FILE_NAME_OPENED) != 0;
}

class WindowsShmOpen final {
public:
    WindowsShmOpen(const fs::path& path, HANDLE guard) noexcept
        : path_(path.c_str()), guard_(guard), previous_(std::exchange(active_, this)) {}
    ~WindowsShmOpen() { active_ = previous_; }
    WindowsShmOpen(const WindowsShmOpen&) = delete;
    WindowsShmOpen& operator=(const WindowsShmOpen&) = delete;

    static bool Installed(sqlite3_vfs* native) {
        if (!native->xGetSystemCall || !native->xSetSystemCall) {
            return false;
        }
        const auto callback = reinterpret_cast<sqlite3_syscall_ptr>(Open);
        static const bool installed = [native, callback] {
            original_ = reinterpret_cast<decltype(original_)>(native->xGetSystemCall(native, "CreateFileW"));
            return original_ && original_ != Open && native->xSetSystemCall(native, "CreateFileW", callback) == SQLITE_OK;
        }();
        return installed && native->xGetSystemCall(native, "CreateFileW") == callback;
    }

    bool Verified(bool alreadyMapped) const noexcept {
        constexpr int expectedOpens = SQLITE_VERSION_NUMBER == 3045000 ? 1 :
            SQLITE_VERSION_NUMBER == 3054001 ? 2 : 0;
        return !denied_ && expectedOpens != 0 && (opened_ == expectedOpens || (alreadyMapped && opened_ == 0));
    }

private:
    static HANDLE WINAPI Open(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                              DWORD disposition, DWORD flags, HANDLE templateFile) noexcept {
        const auto scope = active_;
        if (!scope) {
            return original_(path, access, share, security, disposition, flags, templateFile);
        }
        if (path && std::wstring_view(path) == scope->path_ && access == GENERIC_READ &&
            share == ShareActiveCatalog && (disposition == OPEN_ALWAYS || disposition == OPEN_EXISTING) &&
            !security && !templateFile && !(flags & ~(FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED))) {
            auto reopened = TakeHandle(ReOpenFile(scope->guard_, access, share, flags & FILE_FLAG_OVERLAPPED));
            if (reopened && HasLocalVolume(reopened.get()) && SameDiskObject(scope->guard_, reopened.get())) {
                ++scope->opened_;
                return reopened.release();
            }
        }
        scope->denied_ = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }

    static inline decltype(&CreateFileW) original_ = nullptr;
    static inline thread_local WindowsShmOpen* active_ = nullptr;
    const wchar_t* path_;
    HANDLE guard_;
    WindowsShmOpen* previous_;
    int opened_ = 0;
    bool denied_ = false;
};

}  // namespace

struct Guard {
    bool Pin(const fs::path& catalogPath, Handle& authorizedDatabase, Handle& authorizedParent) {
        auto path = catalogPath.root_path();
        const auto kind = GetDriveTypeW(path.c_str());
        if (kind != DRIVE_FIXED && kind != DRIVE_REMOVABLE) {
            return false;
        }
        parents_.push_back(GuardDiskPath(path, true));
        if (!HasLocalVolume(parents_.back().get())) {
            return false;
        }
        const auto parentPath = catalogPath.relative_path().parent_path();
        for (const auto& component : parentPath) {
            path /= component;
            parents_.push_back(GuardDiskPath(path, true));
            if (!parents_.back()) {
                return false;
            }
        }
        databasePath_ = catalogPath;
        shmPath_ = databasePath_;
        shmPath_ += "-shm";
        database_ = GuardDiskPath(databasePath_, false);
        if (!HasLocalVolume(database_.get())) {
            return false;
        }
        const auto parent = parents_.back().get();
        if (!authorizedDatabase) {
            constexpr DWORD share = ShareActiveCatalog | FILE_SHARE_DELETE;
            auto database = TakeHandle(ReOpenFile(database_.get(), FILE_READ_ATTRIBUTES, share, 0));
            auto directory = TakeHandle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, share, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!SameDiskObject(database.get(), database_.get()) || !SameDiskObject(directory.get(), parent, true)) {
                return false;
            }
            authorizedDatabase = std::move(database);
            authorizedParent = std::move(directory);
        }
        return SameDiskObject(authorizedDatabase.get(), database_.get()) &&
            SameDiskObject(authorizedParent.get(), parent, true);
    }

    int Open(sqlite3_vfs* native, const char* name, sqlite3_file* file, int flags, int* usedFlags) {
        nativeVfs_ = native;
        if (!name || (flags & (SQLITE_OPEN_DELETEONCLOSE | SQLITE_OPEN_EXCLUSIVE))) {
            return SQLITE_CANTOPEN;
        }
        const bool mainDatabase = (flags & SQLITE_OPEN_MAIN_DB) != 0;
        const auto path = fs::u8path(name).make_preferred();
        auto expected = databasePath_;
        HANDLE handle = database_.get();
        if (flags & SQLITE_OPEN_WAL) {
            expected += "-wal";
            if (path.native() != expected.native()) {
                return SQLITE_CANTOPEN;
            }
            if (!wal_ || !shm_) {
                auto wal = GuardDiskPath(expected, false);
                auto shm = GuardDiskPath(shmPath_, false);
                if (!HasLocalVolume(wal.get()) || !HasLocalVolume(shm.get())) {
                    return SQLITE_CANTOPEN;
                }
                wal_ = std::move(wal);
                shm_ = std::move(shm);
            }
            handle = wal_.get();
            flags = (flags & ~(SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)) | SQLITE_OPEN_READONLY;
        } else if (!(flags & SQLITE_OPEN_READONLY) || (flags & (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE))) {
            return SQLITE_CANTOPEN;
        } else if (flags & SQLITE_OPEN_MAIN_JOURNAL) {
            expected += "-journal";
            if (path.native() != expected.native()) {
                return SQLITE_CANTOPEN;
            }
            journal_ = GuardDiskPath(expected, false);
            handle = journal_.get();
        } else if (!mainDatabase) {
            return SQLITE_CANTOPEN;
        }
        if (!handle || path.native() != expected.native()) {
            return SQLITE_CANTOPEN;
        }
        const int result = nativeVfs_->xOpen(nativeVfs_, name, file, flags, usedFlags);
        if (result != SQLITE_OK) {
            return result;
        }
        const auto* methods = file->pMethods;
        HANDLE actual = INVALID_HANDLE_VALUE;
        if (!methods || !methods->xFileControl ||
            methods->xFileControl(file, SQLITE_FCNTL_WIN32_GET_HANDLE, &actual) != SQLITE_OK ||
            !HasLocalVolume(actual) || !SameDiskObject(handle, actual) ||
            (mainDatabase && (methods->iVersion < 2 || !methods->xShmMap))) {
            if (methods) {
                methods->xClose(file);
            }
            file->pMethods = nullptr;
            return SQLITE_CANTOPEN;
        }
        if (mainDatabase) {
            static_cast<sqlite3_io_methods&>(shmMethods_) = *methods;
            shmMethods_.nativeMap = methods->xShmMap;
            shmMethods_.owner = this;
            shmMethods_.xShmMap = MapWindowsShm;
            file->pMethods = &shmMethods_;
        }
        return SQLITE_OK;
    }

    struct WindowsShmMethods : sqlite3_io_methods {
        decltype(sqlite3_io_methods::xShmMap) nativeMap = nullptr;
        Guard* owner = nullptr;
        bool mapped = false;
    };

    static int MapWindowsShm(sqlite3_file* file, int page, int size, int, void volatile** region) {
        const auto& methods = *static_cast<const WindowsShmMethods*>(file->pMethods);
        auto& owner = *methods.owner;
        *region = nullptr;
        if (!owner.shm_ || !WindowsShmOpen::Installed(owner.nativeVfs_)) {
            return SQLITE_IOERR_SHMOPEN;
        }
        WindowsShmOpen scope(owner.shmPath_, owner.shm_.get());
        const int result = methods.nativeMap(file, page, size, 0, region);
        if (!scope.Verified(methods.mapped)) {
            *region = nullptr;
            return SQLITE_IOERR_SHMOPEN;
        }
        owner.shmMethods_.mapped = methods.mapped || (result == SQLITE_READONLY && *region);
        return result;
    }

    fs::path databasePath_;
    fs::path shmPath_;
    std::vector<Handle> parents_;
    Handle database_;
    Handle journal_;
    Handle wal_;
    Handle shm_;
    WindowsShmMethods shmMethods_{};
    sqlite3_vfs* nativeVfs_ = nullptr;
};

void GuardDeleter::operator()(Guard* guard) const noexcept { delete guard; }

GuardPtr MakeGuard() { return GuardPtr(new Guard()); }

bool PinCatalog(Guard& guard, const fs::path& databasePath, Handle& authorizedDatabase,
                Handle& authorizedParent) {
    return guard.Pin(databasePath, authorizedDatabase, authorizedParent);
}

int OpenCatalogFile(Guard& guard, sqlite3_vfs* native, const char* name, sqlite3_file* file,
                    int flags, int* usedFlags) {
    return guard.Open(native, name, file, flags, usedFlags);
}

LocalEntryKind ProbeLocalEntry(const fs::path& path, bool directory) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
            ? LocalEntryKind::Missing : LocalEntryKind::Rejected;
    }
    return !(attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE)) &&
        static_cast<bool>(attributes & FILE_ATTRIBUTE_DIRECTORY) == directory
        ? LocalEntryKind::Present : LocalEntryKind::Rejected;
}

bool IsFixedOrRemovableVolume(const fs::path& path) {
    const auto kind = GetDriveTypeW(path.c_str());
    return kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE;
}

bool DirectoryTreeFoldsCase(const fs::path& path) {
    auto parent = path.root_path();
    for (const auto& part : path.relative_path()) {
        HANDLE handle = CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            return false;
        }
        FILE_CASE_SENSITIVE_INFO caseInfo{};
        const bool insensitive = GetFileInformationByHandleEx(handle, FileCaseSensitiveInfo,
            &caseInfo, sizeof(caseInfo)) && !(caseInfo.Flags & FILE_CS_FLAG_CASE_SENSITIVE_DIR);
        CloseHandle(handle);
        if (!insensitive) {
            return false;
        }
        parent /= part;
    }
    return true;
}

}  // namespace HarkenSearch::ExternalAiWin32
