#pragma once

#include "sqlite3.h"

#include <filesystem>
#include <memory>

namespace HarkenSearch::ExternalAiWin32 {

enum class LocalEntryKind { Present, Missing, Rejected };

LocalEntryKind ProbeLocalEntry(const std::filesystem::path& path, bool directory);
bool IsFixedOrRemovableVolume(const std::filesystem::path& path);
bool DirectoryTreeFoldsCase(const std::filesystem::path& path);

struct Guard;
struct GuardDeleter {
    void operator()(Guard* guard) const noexcept;
};
using GuardPtr = std::unique_ptr<Guard, GuardDeleter>;
GuardPtr MakeGuard();

struct HandleDeleter {
    void operator()(void* handle) const noexcept;
};
using Handle = std::unique_ptr<void, HandleDeleter>;

bool PinCatalog(Guard& guard, const std::filesystem::path& databasePath,
                Handle& authorizedDatabase, Handle& authorizedParent);
int OpenCatalogFile(Guard& guard, sqlite3_vfs* native, const char* name, sqlite3_file* file,
                    int flags, int* usedFlags);

}  // namespace HarkenSearch::ExternalAiWin32
