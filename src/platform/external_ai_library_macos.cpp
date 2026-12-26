#include "external_ai_library_macos.h"
#include "sqlite3.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mount.h>
#include <unistd.h>

namespace HarkenSearch::ExternalAiMac {
namespace {

thread_local const CatalogPin* activeCatalog = nullptr;

bool SameFile(const struct stat& left, const struct stat& right)
{
    return left.st_dev == right.st_dev && left.st_ino == right.st_ino;
}

bool LocalRegularFile(int fd, struct stat& status)
{
    struct statfs volume{};
    return fstat(fd, &status) == 0 && S_ISREG(status.st_mode) &&
           fstatfs(fd, &volume) == 0 && (volume.f_flags & MNT_LOCAL);
}

int OpenForSqlite(const char* path, int flags, int mode)
{
    // SQLite also opens its SHM directly from xShmMap, outside the VFS xOpen.
    // Authorize those opens through the same pinned directory descriptor.
    return activeCatalog ? activeCatalog->OpenReadOnly(path, flags, mode)
                         : open(path, flags, mode);
}

}  // namespace

CatalogPin::CatalogPin(const std::filesystem::path& path)
    : path_(path.u8string()), parent_(path.parent_path().u8string()), name_(path.filename().u8string()),
      wal_(path_ + "-wal"), shm_(path_ + "-shm"), journal_(path_ + "-journal")
{
    parentFd_ = open(parent_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW_ANY | O_CLOEXEC);
    if (parentFd_ < 0) return;
    catalogFd_ = openat(parentFd_, name_.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (catalogFd_ >= 0 && !LocalRegularFile(catalogFd_, catalog_)) {
        close(catalogFd_);
        catalogFd_ = -1;
    }
}

CatalogPin::~CatalogPin()
{
    if (catalogFd_ >= 0) close(catalogFd_);
    if (parentFd_ >= 0) close(parentFd_);
}

bool CatalogPin::StillNamed() const
{
    struct stat originalParent{}, namedParent{}, namedCatalog{};
    return catalogFd_ >= 0 && fstat(parentFd_, &originalParent) == 0 &&
           lstat(parent_.c_str(), &namedParent) == 0 && SameFile(originalParent, namedParent) &&
           fstatat(parentFd_, name_.c_str(), &namedCatalog, AT_SYMLINK_NOFOLLOW) == 0 &&
           SameFile(catalog_, namedCatalog);
}

int CatalogPin::OpenReadOnly(const char* path, int flags, int mode) const
{
    const bool main = path_ == path;
    if (!main && wal_ != path && shm_ != path && journal_ != path) {
        // Permit SQLite's randomness source and standard descriptor recovery.
        if (std::strcmp(path, "/dev/urandom") == 0 || std::strcmp(path, "/dev/null") == 0) {
            return open(path, flags, mode);
        }
        errno = EACCES;
        return -1;
    }
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC)) || !StillNamed()) {
        errno = EACCES;
        return -1;
    }
    const int fd = openat(parentFd_, std::strrchr(path, '/') + 1,
                          flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat status{};
    if (!LocalRegularFile(fd, status) || (main && !SameFile(status, catalog_)) ||
        (shm_ == path && status.st_size == 0)) {
        close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

bool ReadScope::Enter(sqlite3_vfs* native, const CatalogPin& pin)
{
    // The bundled Unix VFS shares its syscall table across its variants.
    // Install once, then select the catalog only while this thread reads it.
    static const bool installed = native && native->xSetSystemCall &&
        native->xSetSystemCall(native, "open", reinterpret_cast<sqlite3_syscall_ptr>(OpenForSqlite)) == SQLITE_OK;
    if (!installed || !pin.StillNamed()) return false;
    previous_ = activeCatalog;
    activeCatalog = &pin;
    entered_ = true;
    return true;
}

ReadScope::~ReadScope()
{
    if (entered_) activeCatalog = previous_;
}

}  // namespace HarkenSearch::ExternalAiMac
