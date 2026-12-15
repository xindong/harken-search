#include <filesystem>
#include <string>

std::filesystem::path Utf8ToPath(const std::string& value) {
    return std::filesystem::path(value);
}

std::string PathToUtf8(const std::filesystem::path& path) {
    return path.string();
}
