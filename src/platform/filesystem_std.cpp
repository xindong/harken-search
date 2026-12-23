#include "filesystem.h"

#include "../FileReadGuard.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>

#ifdef __APPLE__
#include <cstdlib>
#include <string_view>
#include <cerrno>
#include <unistd.h>
#include <sys/mount.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <share.h>
#include "text_encoding.h"
#ifdef CopyFile
#undef CopyFile
#endif
#endif

namespace Platform::FileSystem {

struct DirectoryIterator::Impl {
    bool recursive = false;
    bool open = false;
    std::filesystem::directory_iterator directory;
    std::filesystem::recursive_directory_iterator recursiveDirectory;
    std::string pendingError;
};

namespace {

void fillDirectoryEntry(const std::filesystem::directory_entry& native,
                        DirectoryEntry& outEntry,
                        std::error_code& ec) {
    outEntry = {};
#ifdef _WIN32
    // 用宽松转换（非法 UTF-16 会替换为占位符）而不是 u8string()：
    // u8string() 遇到无法转换的文件名会抛异常，一个坏名字曾经让整个目录的枚举失败。
    outEntry.pathUtf8 = Platform::TextEncoding::WideToUtf8Permissive(native.path().wstring());
#else
    outEntry.pathUtf8 = native.path().u8string();
#endif
    outEntry.isDirectory = native.is_directory(ec);
#ifdef __APPLE__
    // A dangling link (such as /.VolumeIcon.icns) is an entry with no target type.
    if (ec == std::errc::no_such_file_or_directory) {
        std::error_code linkError;
        if (native.is_symlink(linkError)) {
            ec.clear();
            return;
        }
    }
#endif
    if (ec) return;
    outEntry.isRegularFile = native.is_regular_file(ec);
    if (ec || !outEntry.isRegularFile) return;
    std::error_code sizeError;
    const auto size = native.file_size(sizeError);
    if (!sizeError) outEntry.fileSize = size;
}

void copyError(std::string* errorMessage, const std::string& error) {
    if (errorMessage) *errorMessage = error;
}

} // namespace

DirectoryIterator::DirectoryIterator() : impl_(std::make_unique<Impl>()) {}
DirectoryIterator::~DirectoryIterator() = default;

bool DirectoryIterator::Open(const std::string& rootPathUtf8,
                             bool recursive,
                             bool skipPermissionDenied) {
    Close();
    std::error_code ec;
    const auto options = skipPermissionDenied
        ? std::filesystem::directory_options::skip_permission_denied
        : std::filesystem::directory_options::none;
    try {
        impl_->recursive = recursive;
        if (recursive) {
            impl_->recursiveDirectory = std::filesystem::recursive_directory_iterator(
                std::filesystem::u8path(rootPathUtf8), options, ec);
        } else {
            impl_->directory = std::filesystem::directory_iterator(
                std::filesystem::u8path(rootPathUtf8), options, ec);
        }
    } catch (const std::exception& e) {
        impl_->pendingError = e.what();
        return false;
    }
    if (ec) {
        impl_->pendingError = ec.message();
        return false;
    }
    impl_->open = true;
    return true;
}

DirectoryReadStatus DirectoryIterator::Next(DirectoryEntry& outEntry,
                                             std::string* errorMessage) {
    outEntry = {};
    if (errorMessage) errorMessage->clear();
    if (!impl_->open) return DirectoryReadStatus::End;
    if (!impl_->pendingError.empty()) {
        copyError(errorMessage, impl_->pendingError);
        impl_->pendingError.clear();
        return DirectoryReadStatus::Error;
    }

    std::error_code entryError;
    std::error_code incrementError;
    try {
        if (impl_->recursive) {
            if (impl_->recursiveDirectory == std::filesystem::recursive_directory_iterator()) {
                impl_->open = false;
                return DirectoryReadStatus::End;
            }
            const auto native = *impl_->recursiveDirectory;
            fillDirectoryEntry(native, outEntry, entryError);
            impl_->recursiveDirectory.increment(incrementError);
        } else {
            if (impl_->directory == std::filesystem::directory_iterator()) {
                impl_->open = false;
                return DirectoryReadStatus::End;
            }
            const auto native = *impl_->directory;
            fillDirectoryEntry(native, outEntry, entryError);
            impl_->directory.increment(incrementError);
        }
    } catch (const std::exception& e) {
        // 单个条目抛异常（例如文件名无法转换）只丢这一条，不断整个目录。
        copyError(errorMessage, e.what());
        return DirectoryReadStatus::Error;
    }
    if (entryError) copyError(errorMessage, entryError.message());
    if (incrementError) impl_->pendingError = incrementError.message();
    if (entryError) return DirectoryReadStatus::Error;
    return DirectoryReadStatus::Entry;
}

bool DirectoryIterator::IsOpen() const {
    return impl_->open;
}

void DirectoryIterator::Close() {
    impl_->directory = std::filesystem::directory_iterator();
    impl_->recursiveDirectory = std::filesystem::recursive_directory_iterator();
    impl_->pendingError.clear();
    impl_->open = false;
}

struct StreamWriter::Impl {
    std::ofstream stream;
};

StreamWriter::StreamWriter() : impl_(std::make_unique<Impl>()) {}
StreamWriter::~StreamWriter() = default;

bool StreamWriter::Open(const std::string& pathUtf8, bool append, bool binary) {
    Close();
    std::ios::openmode mode = std::ios::out | (append ? std::ios::app : std::ios::trunc);
    if (binary) mode |= std::ios::binary;
    impl_->stream.open(std::filesystem::u8path(pathUtf8), mode);
    return impl_->stream.is_open();
}

bool StreamWriter::Write(std::string_view bytes) {
    if (!impl_->stream.is_open()) return false;
    impl_->stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return impl_->stream.good();
}

bool StreamWriter::Flush() {
    if (!impl_->stream.is_open()) return false;
    impl_->stream.flush();
    return impl_->stream.good();
}

std::int64_t StreamWriter::Tell() const {
    if (!impl_->stream.is_open()) return -1;
    auto& stream = impl_->stream;
    stream.clear();
    stream.seekp(0, std::ios::end);
    if (!stream.good()) return -1;
    const auto position = stream.tellp();
    if (position == std::streampos(std::streamoff(-1))) return -1;
    return static_cast<std::int64_t>(position);
}

void StreamWriter::Close() {
    (void)CloseChecked();
}

bool StreamWriter::CloseChecked() {
    if (!impl_->stream.is_open()) return false;
    impl_->stream.close();
    const bool succeeded = !impl_->stream.fail();
    impl_->stream.clear();
    return succeeded;
}

bool StreamWriter::IsOpen() const {
    return impl_->stream.is_open();
}

// C stdio instead of std::ifstream: only stdio says whether a short read was the
// end of the file or a disk error, and FileReadGuard needs to know which.
// The stream states below keep std::ifstream's rules for Read, Seek and Tell.
struct StreamReader::Impl {
    std::FILE* file = nullptr;
    bool atEnd = false;
    bool failed = false;
};

StreamReader::StreamReader() : impl_(std::make_unique<Impl>()) {}
StreamReader::~StreamReader() {
    if (impl_) Close();
}
StreamReader::StreamReader(StreamReader&&) noexcept = default;
StreamReader& StreamReader::operator=(StreamReader&& other) noexcept {
    if (this != &other) {
        if (impl_) Close();
        impl_ = std::move(other.impl_);
    }
    return *this;
}

bool StreamReader::Open(const std::string& pathUtf8, bool binary) {
    Close();
    try {
        const auto path = std::filesystem::u8path(pathUtf8);
#ifdef _WIN32
        impl_->file = _wfsopen(path.c_str(), binary ? L"rb" : L"r", _SH_DENYNO);
#else
        impl_->file = std::fopen(path.c_str(), binary ? "rb" : "r");
#endif
    } catch (...) {
        return false;
    }
    impl_->failed = impl_->file == nullptr;
    return impl_->file != nullptr;
}

size_t StreamReader::Read(void* destination, size_t bytes) {
    if (!impl_->file || !destination || bytes == 0) return 0;
    if (impl_->atEnd || impl_->failed) {
        impl_->failed = true;
        return 0;
    }
    const size_t got = HarkenSearch::FileReadGuard::Read(destination, 1, bytes, impl_->file);
    if (got < bytes) impl_->atEnd = impl_->failed = true;
    return got;
}

bool StreamReader::Seek(int64_t offset, StreamSeekOrigin origin) {
    if (!impl_->file) return false;
    impl_->atEnd = false;
    if (impl_->failed) return false;
    const int whence = origin == StreamSeekOrigin::Begin
        ? SEEK_SET
        : (origin == StreamSeekOrigin::Current ? SEEK_CUR : SEEK_END);
#ifdef _WIN32
    impl_->failed = _fseeki64(impl_->file, offset, whence) != 0;
#else
    impl_->failed = fseeko(impl_->file, static_cast<off_t>(offset), whence) != 0;
#endif
    return !impl_->failed;
}

int64_t StreamReader::Tell() const {
    if (!impl_->file || impl_->failed) return -1;
#ifdef _WIN32
    const int64_t position = _ftelli64(impl_->file);
#else
    const int64_t position = static_cast<int64_t>(ftello(impl_->file));
#endif
    return position < 0 ? -1 : position;
}

bool StreamReader::Good() const {
    return !impl_->atEnd && !impl_->failed;
}

void StreamReader::Clear() {
    impl_->atEnd = impl_->failed = false;
    if (impl_->file) std::clearerr(impl_->file);
}

void StreamReader::Close() {
    if (impl_->file) std::fclose(impl_->file);
    *impl_ = Impl{};
}

bool StreamReader::IsOpen() const {
    return impl_->file != nullptr;
}

bool CanOpenFileForRead(const std::string& pathUtf8) {
    FILE* file = nullptr;
#ifdef _MSC_VER
    fopen_s(&file, pathUtf8.c_str(), "rb");
#else
    file = std::fopen(pathUtf8.c_str(), "rb");
#endif
    if (!file) return false;
    std::fclose(file);
    return true;
}

bool Exists(const std::string& pathUtf8) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(std::filesystem::u8path(pathUtf8), ec);
    return exists && !ec;
}

#ifndef _WIN32
bool IsNetworkPath(const std::string& pathUtf8) {
    if (pathUtf8.size() >= 2 && pathUtf8[0] == '/' && pathUtf8[1] == '/') {
        return true;
    }
    if (pathUtf8.size() >= 6) {
        const auto prefix = pathUtf8.substr(0, 6);
        if (prefix == "smb://" || prefix == "SMB://") {
            return true;
        }
    }
    return false;
}

#ifdef __APPLE__
LocalEntryStatus ProbeAppleLocalEntry(const std::string& pathUtf8, bool directory) {
    namespace fs = std::filesystem;
    std::error_code error;
    const auto path = fs::u8path(pathUtf8);
    const auto status = fs::symlink_status(path, error);
    if (status.type() == fs::file_type::not_found) return LocalEntryStatus::Missing;
    struct statfs volume{};
    const bool typeMatches = directory ? fs::is_directory(status) : fs::is_regular_file(status);
    return !error && typeMatches && statfs(path.c_str(), &volume) == 0 && (volume.f_flags & MNT_LOCAL)
        ? LocalEntryStatus::Present : LocalEntryStatus::Rejected;
}
bool IsNetworkScanPath(const std::string& pathUtf8) {
    if (IsNetworkPath(pathUtf8)) return true;
    if (pathUtf8.empty() || pathUtf8.front() != '/') return false;

    const auto path = std::filesystem::u8path(pathUtf8).lexically_normal().u8string();
    struct statfs* mountData = nullptr;
    const int count = getmntinfo_r_np(&mountData, MNT_NOWAIT);
    const std::unique_ptr<struct statfs, decltype(&std::free)> mounts(mountData, &std::free);
    size_t longestMatch = 0;
    bool isNetwork = false;
    for (int index = 0; index < count; ++index) {
        const auto& mount = mounts.get()[index];
        const std::string_view point(mount.f_mntonname);
        if (point.size() <= longestMatch || path.compare(0, point.size(), point) != 0 ||
            (point != "/" && path.size() > point.size() && path[point.size()] != '/')) {
            continue;
        }

        longestMatch = point.size();
        const std::string_view type(mount.f_fstypename);
        isNetwork = type == "smbfs" || type == "nfs";
    }
    return isNetwork;
}
#endif

PathStatus ProbePath(const std::string& pathUtf8, std::string* errorMessage) {
    if (errorMessage) errorMessage->clear();
    try {
        const auto path = std::filesystem::u8path(pathUtf8);
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec);
        if (ec) {
            if (errorMessage) *errorMessage = ec.message();
            return PathStatus::Error;
        }
#ifdef __APPLE__
        if (!exists && path.is_absolute()) {
            auto component = path.begin();
            if (++component != path.end() && *component == "Volumes" &&
                ++component != path.end() && !component->empty() &&
                *component != "." && *component != "..") {
                const auto volume = std::filesystem::path("/Volumes") / *component;
                if (!std::filesystem::is_directory(volume, ec)) {
                    if (errorMessage && ec) *errorMessage = ec.message();
                    return PathStatus::Unreachable;
                }
            }
        }
#endif
        return exists ? PathStatus::Present : PathStatus::Missing;
    } catch (const std::exception& error) {
        if (errorMessage) *errorMessage = error.what();
        return PathStatus::Error;
    }
}
#endif

#ifndef _WIN32
PathAttributes QueryPathAttributes(const std::string&) {
    return {};
}
#endif

bool IsWriteDenied(const std::string& pathUtf8) {
#ifdef __APPLE__
    const auto native = std::filesystem::u8path(pathUtf8);
    return access(native.c_str(), W_OK) != 0 && (errno == EACCES || errno == EROFS);
#else
    (void)pathUtf8;
    return false;
#endif
}
bool IsDirectory(const std::string& pathUtf8) {
    std::error_code ec;
    const bool isDirectory = std::filesystem::is_directory(std::filesystem::u8path(pathUtf8), ec);
    return isDirectory && !ec;
}

bool CreateDirectories(const std::string& pathUtf8) {
    std::error_code ec;
    const bool created = std::filesystem::create_directories(std::filesystem::u8path(pathUtf8), ec);
    return created && !ec;
}

bool EnsureDirectoryExists(const std::string& pathUtf8) {
    const auto path = std::filesystem::u8path(pathUtf8);
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec) return false;
    const bool isDirectory = std::filesystem::is_directory(path, ec);
    return isDirectory && !ec;
}

RegularFileInfo ProbeRegularFile(const std::string& pathUtf8) {
    RegularFileInfo info;
    const auto path = std::filesystem::u8path(pathUtf8);
    std::error_code ec;
    info.isRegularFile = std::filesystem::is_regular_file(path, ec);
    if (ec || !info.isRegularFile) return info;
    info.sizeBytes = std::filesystem::file_size(path, ec);
    if (ec) {
        info.sizeBytes = std::numeric_limits<uint64_t>::max();
        return info;
    }
    info.sizeAvailable = true;
    return info;
}

bool CopyFile(const std::string& sourcePathUtf8,
              const std::string& targetPathUtf8,
              bool overwrite,
              std::string* errorMessage) {
    if (errorMessage) errorMessage->clear();
    std::error_code ec;
    const auto options = overwrite ? std::filesystem::copy_options::overwrite_existing
                                   : std::filesystem::copy_options::skip_existing;
    std::filesystem::copy_file(std::filesystem::u8path(sourcePathUtf8),
                               std::filesystem::u8path(targetPathUtf8), options, ec);
    if (!ec) return true;
    if (errorMessage) *errorMessage = ec.message();
    return false;
}

bool Rename(const std::string& sourcePathUtf8,
            const std::string& targetPathUtf8,
            std::string* errorMessage) {
    if (errorMessage) errorMessage->clear();
    std::error_code ec;
    std::filesystem::rename(std::filesystem::u8path(sourcePathUtf8),
                            std::filesystem::u8path(targetPathUtf8), ec);
    if (!ec) return true;
    if (errorMessage) *errorMessage = ec.message();
    return false;
}

bool RemoveFile(const std::string& pathUtf8, std::string* errorMessage) {
    if (errorMessage) errorMessage->clear();
    std::error_code ec;
    const bool removed = std::filesystem::remove(std::filesystem::u8path(pathUtf8), ec);
    if (removed && !ec) return true;
    if (errorMessage && ec) *errorMessage = ec.message();
    return false;
}

CopyFileResult CopyFileWithSystemError(const std::string& sourcePathUtf8,
                                       const std::string& targetPathUtf8,
                                       bool overwrite) noexcept {
    CopyFileResult result;
#ifdef _WIN32
    const std::wstring source = Platform::TextEncoding::Utf8ToWidePermissive(sourcePathUtf8);
    const std::wstring target = Platform::TextEncoding::Utf8ToWidePermissive(targetPathUtf8);
    if (::CopyFileW(source.c_str(), target.c_str(), overwrite ? FALSE : TRUE)) {
        result.success = true;
        return result;
    }
    result.systemError = static_cast<std::uint32_t>(::GetLastError());
    result.errorMessage = "CopyFileW failed";
    return result;
#else
    std::error_code ec;
    const auto options = overwrite ? std::filesystem::copy_options::overwrite_existing
                                   : std::filesystem::copy_options::skip_existing;
    std::filesystem::copy_file(std::filesystem::u8path(sourcePathUtf8),
                               std::filesystem::u8path(targetPathUtf8), options, ec);
    result.success = !ec;
    if (ec) {
        result.systemError = static_cast<std::uint32_t>(ec.value());
        result.errorMessage = ec.message();
    }
    return result;
#endif
}

bool RemoveAll(const std::string& pathUtf8, std::string* errorMessage) {
    if (errorMessage) errorMessage->clear();
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::u8path(pathUtf8), ec);
    if (!ec) return true;
    if (errorMessage) *errorMessage = ec.message();
    return false;
}

bool ResizeFile(const std::string& pathUtf8,
                uint64_t sizeBytes,
                std::string* errorMessage) {
    if (errorMessage) errorMessage->clear();
    std::error_code ec;
    std::filesystem::resize_file(std::filesystem::u8path(pathUtf8), sizeBytes, ec);
    if (!ec) return true;
    if (errorMessage) *errorMessage = ec.message();
    return false;
}

bool Equivalent(const std::string& leftPathUtf8,
                const std::string& rightPathUtf8) {
    try {
        std::error_code ec;
        const bool equivalent = std::filesystem::equivalent(
            std::filesystem::u8path(leftPathUtf8),
            std::filesystem::u8path(rightPathUtf8), ec);
        return equivalent && !ec;
    } catch (...) {
        return false;
    }
}

std::string CurrentDirectory() {
    std::error_code ec;
    const auto path = std::filesystem::current_path(ec);
    return ec ? std::string() : path.u8string();
}

std::string AbsolutePath(const std::string& pathUtf8) {
    std::error_code error;
    const auto path = std::filesystem::absolute(std::filesystem::u8path(pathUtf8), error);
    return error ? std::string() : path.u8string();
}
std::string CanonicalPath(const std::string& pathUtf8) {
    std::error_code error;
    const auto path = std::filesystem::canonical(std::filesystem::u8path(pathUtf8), error);
    return error ? std::string() : path.u8string();
}

bool IsDirectoryNoFollow(const std::string& pathUtf8) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(std::filesystem::u8path(pathUtf8), error);
    return !error && std::filesystem::is_directory(status);
}
std::string WeaklyCanonical(const std::string& pathUtf8) {
    std::error_code ec;
    const auto path = std::filesystem::weakly_canonical(std::filesystem::u8path(pathUtf8), ec);
    return ec ? std::string() : path.u8string();
}

std::string RelativePath(const std::string& targetPathUtf8,
                         const std::string& basePathUtf8) {
    std::error_code ec;
    const auto path = std::filesystem::relative(std::filesystem::u8path(targetPathUtf8),
                                                std::filesystem::u8path(basePathUtf8), ec);
    return ec ? std::string() : path.generic_string();
}

TemporaryDirectoryResult QueryTemporaryDirectory() {
    TemporaryDirectoryResult result;
    std::error_code ec;
    const auto path = std::filesystem::temp_directory_path(ec);
    if (ec || path.empty()) {
        result.error = ec;
        return result;
    }
    result.status = TemporaryDirectoryStatus::Success;
    result.pathUtf8 = path.u8string();
    result.error.clear();
    return result;
}

std::string TemporaryDirectory() {
    const TemporaryDirectoryResult result = QueryTemporaryDirectory();
    if (result.status != TemporaryDirectoryStatus::Success) return {};
    return result.pathUtf8;
}

std::vector<uint8_t> ReadFileBytes(const std::string& pathUtf8) {
    return ReadFileBytes(pathUtf8, static_cast<size_t>(-1));
}

std::vector<uint8_t> ReadFileBytes(const std::string& pathUtf8, size_t maxBytes) {
    std::ifstream input(std::filesystem::u8path(pathUtf8), std::ios::binary | std::ios::ate);
    if (!input.is_open()) return {};
    const auto size = static_cast<size_t>(input.tellg());
    if (size == 0 || size > maxBytes) return {};
    input.seekg(0);
    std::vector<uint8_t> bytes(size);
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!input) return {};
    return bytes;
}

int64_t LastWriteTimeUnixSeconds(const std::string& pathUtf8) {
    std::error_code ec;
    const auto ft = std::filesystem::last_write_time(std::filesystem::u8path(pathUtf8), ec);
    if (ec) return 0;
    const auto sctp = std::chrono::time_point_cast<std::chrono::seconds>(
        ft - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    return sctp.time_since_epoch().count();
}

FilePathKind QueryFilePathKind(const std::string& pathUtf8, PathLinkMode linkMode) {
    namespace fs = std::filesystem;
    const auto path = fs::u8path(pathUtf8);
    std::error_code error;
    const auto status = linkMode == PathLinkMode::Follow ? fs::status(path, error) : fs::symlink_status(path, error);
    if (status.type() == fs::file_type::not_found &&
        (!error || error == std::errc::no_such_file_or_directory)) return FilePathKind::Missing;
    if (error || !fs::status_known(status)) return FilePathKind::Error;
    if (fs::is_regular_file(status)) return FilePathKind::RegularFile;
    if (fs::is_symlink(status)) return FilePathKind::Symlink;
    return FilePathKind::Other;
}

bool ReadFileText(const std::string& pathUtf8, std::string& outText) {
    std::ifstream input(std::filesystem::u8path(pathUtf8));
    if (!input.is_open()) return false;
    outText.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return true;
}

bool ReadFileBinaryText(const std::string& pathUtf8, std::string& outText) {
    std::ifstream input(std::filesystem::u8path(pathUtf8), std::ios::binary);
    std::string text;
    char buffer[4096];
    while (input) {
        input.read(buffer, sizeof(buffer));
        text.append(buffer, static_cast<std::size_t>(input.gcount()));
    }
    if (input.bad() || !input.eof()) return false;
    outText.swap(text);
    return true;
}

bool WriteFileText(const std::string& pathUtf8, const std::string& text) {
    std::ofstream output(std::filesystem::u8path(pathUtf8), std::ios::out | std::ios::trunc);
    if (!output.is_open()) return false;
    output << text;
    return output.good();
}

bool AppendFileText(const std::string& pathUtf8, const std::string& text) {
    std::ofstream output(std::filesystem::u8path(pathUtf8), std::ios::out | std::ios::app);
    if (!output.is_open()) return false;
    output << text;
    return output.good();
}

#ifndef _WIN32
bool AtomicFileReplace(const std::string& targetPathUtf8, const std::string& sourcePathUtf8) {
    std::error_code ec;
    std::filesystem::rename(std::filesystem::u8path(sourcePathUtf8),
                            std::filesystem::u8path(targetPathUtf8), ec);
    return !ec;
}
#endif



#ifndef _WIN32
bool PathExists(const std::filesystem::path& path, std::error_code& error) {
    return std::filesystem::exists(path, error);
}
bool RemovePath(const std::filesystem::path& path, std::error_code& error) {
    return std::filesystem::remove(path, error);
}
bool RenamePath(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error) {
    std::filesystem::rename(from, to, error);
    return !error;
}
bool CreatePathHardLink(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error) {
    std::filesystem::create_hard_link(from, to, error);
    return !error;
}
std::uintmax_t FileByteSize(const std::filesystem::path& path, std::error_code& error) {
    return std::filesystem::file_size(path, error);
}
bool IsRegularFile(const std::filesystem::path& path, std::error_code& error) {
    return std::filesystem::is_regular_file(path, error);
}
void CreateDirectoryTree(const std::filesystem::path& path, std::error_code& error) {
    std::filesystem::create_directories(path, error);
}
bool CreateSingleDirectory(const std::filesystem::path& path, std::error_code& error) {
    return std::filesystem::create_directory(path, error);
}
bool LastWriteNanoseconds(const std::filesystem::path& path, std::int64_t& nanos, std::error_code& error) {
    const auto stamp = std::filesystem::last_write_time(path, error);
    if (error) return false;
    nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(stamp.time_since_epoch()).count();
    return true;
}

std::optional<std::string> ReadBinaryFileIfSizeAtMost(const std::filesystem::path& path,
                                                      std::uint64_t maxBytes) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > maxBytes) return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
        input.peek() != std::char_traits<char>::eof()) {
        return std::nullopt;
    }
    return bytes;
}

#endif

#ifdef __APPLE__
std::string ImmutableDatabaseUri(const std::string& dbPath) {
    std::error_code error;
    const auto path = std::filesystem::canonical(std::filesystem::path(dbPath), error);
    if (error) return {};

    const auto status = std::filesystem::status(path, error);
    using Permissions = std::filesystem::perms;
    constexpr auto writePermissions = Permissions::owner_write |
                                      Permissions::group_write |
                                      Permissions::others_write;
    if (error || !std::filesystem::is_regular_file(status) ||
        status.permissions() == Permissions::unknown ||
        (status.permissions() & writePermissions) != Permissions::none) {
        return {};
    }

    const std::string pathUtf8 = path.string();
    for (const char* suffix : {"-wal", "-shm", "-journal"}) {
        if (ProbePath(pathUtf8 + suffix) != PathStatus::Missing) return {};
    }

    constexpr char hex[] = "0123456789ABCDEF";
    std::string uri = "file:";
    for (const unsigned char byte : pathUtf8) {
        if (byte == '%' || byte == '?' || byte == '#') {
            uri += '%';
            uri += hex[byte >> 4];
            uri += hex[byte & 0x0F];
        } else {
            uri += static_cast<char>(byte);
        }
    }
    return uri + "?immutable=1";
}

AppleMount ProbeAppleLocalDirectory(const std::filesystem::path& path) {
    struct statfs volume{};
    if (statfs(path.c_str(), &volume) != 0) {
        return {errno == ENOENT ? AppleMountStatus::Missing : AppleMountStatus::Rejected, {}};
    }
    if (!(volume.f_flags & MNT_LOCAL)) return {AppleMountStatus::Rejected, {}};
    std::error_code error;
    if (!std::filesystem::is_directory(path, error) || error) return {AppleMountStatus::Rejected, {}};
    return {AppleMountStatus::Ready, volume.f_mntonname};
}

bool AppleMountPoint(const std::filesystem::path& path, std::string& mountPoint) {
    struct statfs volume{};
    if (statfs(path.c_str(), &volume) != 0) return false;
    mountPoint = volume.f_mntonname;
    return true;
}
#endif
#ifndef _WIN32
bool IsLocalVolumeRoot(const std::filesystem::path&) {
    return true;
}
#endif

} // namespace Platform::FileSystem
