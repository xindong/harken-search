#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace Platform::FileSystem {

// @stage7-contract
// API contract: path arguments are UTF-8. Free functions do not retain caller
// storage and report ordinary operation failure through false, status values,
// empty results, or the documented error output parameter. DirectoryIterator,
// StreamWriter, and StreamReader own their native handles and are move-only or
// non-copyable as declared. Callers must serialize operations on one instance;
// independent instances may be used from different threads.

enum class DirectoryReadStatus {
    Entry,
    End,
    Error,
};

struct DirectoryEntry {
    std::string pathUtf8;
    bool isDirectory = false;
    bool isRegularFile = false;
    uint64_t fileSize = 0;
};

struct RegularFileInfo {
    bool isRegularFile = false;
    bool sizeAvailable = false;
    uint64_t sizeBytes = 0;
};

struct PathAttributes {
    bool hidden = false;
    bool system = false;
    bool temporary = false;
};

struct CopyFileResult {
    bool success = false;
    std::uint32_t systemError = 0;
    std::string errorMessage;
};

class DirectoryIterator {
public:
    DirectoryIterator();
    ~DirectoryIterator();
    DirectoryIterator(const DirectoryIterator&) = delete;
    DirectoryIterator& operator=(const DirectoryIterator&) = delete;

    bool Open(const std::string& rootPathUtf8, bool recursive, bool skipPermissionDenied);
    DirectoryReadStatus Next(DirectoryEntry& outEntry,
                             std::string* errorMessage = nullptr);
    bool IsOpen() const;
    void Close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

bool CanOpenFileForRead(const std::string& pathUtf8);
bool Exists(const std::string& pathUtf8);
enum class PathStatus {
    Missing,
    Present,
    Error,
    Unreachable,
};
PathStatus ProbePath(const std::string& pathUtf8,
                     std::string* errorMessage = nullptr);
enum class FilePathKind { Missing, RegularFile, Symlink, Other, Error };
enum class PathLinkMode { Follow, NoFollow };
FilePathKind QueryFilePathKind(const std::string& pathUtf8, PathLinkMode linkMode);
bool IsNetworkPath(const std::string& pathUtf8);
#ifdef __APPLE__
bool IsNetworkScanPath(const std::string& pathUtf8);
enum class LocalEntryStatus { Present, Missing, Rejected };
LocalEntryStatus ProbeAppleLocalEntry(const std::string& pathUtf8, bool directory);
#else
inline bool IsNetworkScanPath(const std::string& pathUtf8) {
    return IsNetworkPath(pathUtf8);
}
#endif
PathAttributes QueryPathAttributes(const std::string& pathUtf8);
bool IsDirectory(const std::string& pathUtf8);
bool IsLocalVolumeRoot(const std::filesystem::path& root);
bool IsWriteDenied(const std::string& pathUtf8);
bool CreateDirectories(const std::string& pathUtf8);
bool EnsureDirectoryExists(const std::string& pathUtf8);
RegularFileInfo ProbeRegularFile(const std::string& pathUtf8);
bool CopyFile(const std::string& sourcePathUtf8,
              const std::string& targetPathUtf8,
              bool overwrite,
              std::string* errorMessage = nullptr);
CopyFileResult CopyFileWithSystemError(const std::string& sourcePathUtf8,
                                       const std::string& targetPathUtf8,
                                       bool overwrite) noexcept;
bool Rename(const std::string& sourcePathUtf8,
            const std::string& targetPathUtf8,
            std::string* errorMessage = nullptr);
bool RemoveFile(const std::string& pathUtf8,
                std::string* errorMessage = nullptr);
bool RemoveAll(const std::string& pathUtf8,
               std::string* errorMessage = nullptr);
bool ResizeFile(const std::string& pathUtf8,
                uint64_t sizeBytes,
                std::string* errorMessage = nullptr);
bool Equivalent(const std::string& leftPathUtf8,
                const std::string& rightPathUtf8);
std::string CurrentDirectory();
std::string WeaklyCanonical(const std::string& pathUtf8);
std::string CanonicalPath(const std::string& pathUtf8);
bool IsDirectoryNoFollow(const std::string& pathUtf8);
std::string AbsolutePath(const std::string& pathUtf8);
std::string RelativePath(const std::string& targetPathUtf8,
                         const std::string& basePathUtf8);
enum class TemporaryDirectoryStatus {
    Success,
    QueryFailed,
};

struct TemporaryDirectoryResult {
    TemporaryDirectoryStatus status = TemporaryDirectoryStatus::QueryFailed;
    std::string pathUtf8;
    std::error_code error;
};

TemporaryDirectoryResult QueryTemporaryDirectory();
std::string TemporaryDirectory();
std::vector<uint8_t> ReadFileBytes(const std::string& pathUtf8);
std::vector<uint8_t> ReadFileBytes(const std::string& pathUtf8, size_t maxBytes);
int64_t LastWriteTimeUnixSeconds(const std::string& pathUtf8);
bool ReadFileText(const std::string& pathUtf8, std::string& outText);
bool ReadFileBinaryText(const std::string& pathUtf8, std::string& outText);
bool WriteFileText(const std::string& pathUtf8, const std::string& text);
bool AppendFileText(const std::string& pathUtf8, const std::string& text);

class StreamWriter {
public:
    StreamWriter();
    ~StreamWriter();
    StreamWriter(const StreamWriter&) = delete;
    StreamWriter& operator=(const StreamWriter&) = delete;

    // Precondition: pathUtf8 names a writable file. Postcondition: a successful
    // open owns one persistent stream until Close or destruction.
    bool Open(const std::string& pathUtf8, bool append, bool binary);
    bool Write(std::string_view bytes);
    bool Flush();
    std::int64_t Tell() const;
    void Close();
    // Closes and flushes pending bytes, reporting write/close failure. False if
    // no stream is open; the handle is released even when closing fails.
    bool CloseChecked();
    bool IsOpen() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

enum class StreamSeekOrigin {
    Begin,
    Current,
    End,
};

class StreamReader {
public:
    StreamReader();
    ~StreamReader();
    StreamReader(const StreamReader&) = delete;
    StreamReader& operator=(const StreamReader&) = delete;
    StreamReader(StreamReader&&) noexcept;
    StreamReader& operator=(StreamReader&&) noexcept;

    // Precondition: pathUtf8 names a readable file. Postcondition: reads are
    // incremental and never materialize the whole file in the PAL.
    bool Open(const std::string& pathUtf8, bool binary);
    size_t Read(void* destination, size_t bytes);
    bool Seek(int64_t offset, StreamSeekOrigin origin);
    int64_t Tell() const;
    bool Good() const;
    void Clear();
    void Close();
    bool IsOpen() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

bool AtomicFileReplace(const std::string& targetPathUtf8,
                       const std::string& sourcePathUtf8);


std::optional<std::string> ReadBinaryFileIfSizeAtMost(const std::filesystem::path& path,
                                                      std::uint64_t maxBytes);

#ifdef __APPLE__
std::string ImmutableDatabaseUri(const std::string& dbPath);

enum class AppleMountStatus { Missing, Rejected, Ready };
struct AppleMount {
    AppleMountStatus status = AppleMountStatus::Rejected;
    std::string mountPoint;
};
// Same local-volume and directory check the external AI root selection used.
AppleMount ProbeAppleLocalDirectory(const std::filesystem::path& path);
bool AppleMountPoint(const std::filesystem::path& path, std::string& mountPoint);
#endif

bool PathExists(const std::filesystem::path& path, std::error_code& error);
bool RemovePath(const std::filesystem::path& path, std::error_code& error);
bool RenamePath(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error);
bool CreatePathHardLink(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error);
std::uintmax_t FileByteSize(const std::filesystem::path& path, std::error_code& error);
bool IsRegularFile(const std::filesystem::path& path, std::error_code& error);
void CreateDirectoryTree(const std::filesystem::path& path, std::error_code& error);
bool CreateSingleDirectory(const std::filesystem::path& path, std::error_code& error);
bool LastWriteNanoseconds(const std::filesystem::path& path, std::int64_t& nanos, std::error_code& error);

} // namespace Platform::FileSystem
