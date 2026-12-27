#pragma once

#include <filesystem>
#include <string>
#include <sys/stat.h>

struct sqlite3_vfs;

namespace HarkenSearch::ExternalAiMac {

// Pins the selected parent and catalog for the lifetime of the MCP connection.
class CatalogPin {
public:
    explicit CatalogPin(const std::filesystem::path& path);
    ~CatalogPin();
    CatalogPin(const CatalogPin&) = delete;
    CatalogPin& operator=(const CatalogPin&) = delete;

    bool StillNamed() const;
    int OpenReadOnly(const char* path, int flags, int mode) const;

private:
    const std::string path_;
    const std::string parent_;
    const std::string name_;
    const std::string wal_;
    const std::string shm_;
    const std::string journal_;
    int parentFd_ = -1;
    int catalogFd_ = -1;
    struct stat catalog_{};
};

class ReadScope {
public:
    ReadScope() = default;
    ~ReadScope();
    ReadScope(const ReadScope&) = delete;
    ReadScope& operator=(const ReadScope&) = delete;

    bool Enter(sqlite3_vfs* native, const CatalogPin& pin);

private:
    const CatalogPin* previous_ = nullptr;
    bool entered_ = false;
};

}  // namespace HarkenSearch::ExternalAiMac
