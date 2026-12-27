#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>

// File access for the REAPER project reader. Every decoder target links the
// reader, so this stays standard C++ with no further platform dependencies.
// The path queries throw std::filesystem::filesystem_error on failure.
namespace Platform::ReaperProjectFiles {

std::filesystem::path Canonical(const std::filesystem::path& path);
std::filesystem::path Absolute(const std::filesystem::path& path);
bool IsRegularFile(const std::filesystem::path& path);
bool IsDirectory(const std::filesystem::path& path);
std::uintmax_t ByteSize(const std::filesystem::path& path);
bool WrittenNoLaterThan(const std::filesystem::path& path, const std::filesystem::path& reference);

class Reader {
public:
    explicit Reader(const std::filesystem::path& path);
    bool Read(void* destination, std::size_t bytes);
    void Seek(std::uint64_t offset);

private:
    std::ifstream file_;
};

}
