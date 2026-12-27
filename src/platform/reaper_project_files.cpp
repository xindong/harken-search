#include "reaper_project_files.h"

namespace Platform::ReaperProjectFiles {

namespace fs = std::filesystem;

fs::path Canonical(const fs::path& path) { return fs::canonical(path); }
fs::path Absolute(const fs::path& path) { return fs::absolute(path); }
bool IsRegularFile(const fs::path& path) { return fs::is_regular_file(path); }
bool IsDirectory(const fs::path& path) { return fs::is_directory(path); }
std::uintmax_t ByteSize(const fs::path& path) { return fs::file_size(path); }

bool WrittenNoLaterThan(const fs::path& path, const fs::path& reference) {
    return fs::last_write_time(path) <= fs::last_write_time(reference);
}

Reader::Reader(const fs::path& path) : file_(path, std::ios::binary) {}

bool Reader::Read(void* destination, std::size_t bytes) {
    return static_cast<bool>(file_.read(static_cast<char*>(destination), static_cast<std::streamsize>(bytes)));
}

void Reader::Seek(std::uint64_t offset) {
    file_.seekg(static_cast<std::streamoff>(offset));
}

}
