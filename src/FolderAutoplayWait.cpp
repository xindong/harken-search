#include "FolderAutoplayWait.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace aura::folder_autoplay {
namespace {

std::string ComparableFolderPath(std::string path) {
    if (path.size() >= 8 && path.compare(0, 8, "\\\\?\\UNC\\") == 0) {
        path = "\\\\" + path.substr(8);
    } else if (path.size() >= 4 && path.compare(0, 4, "\\\\?\\") == 0) {
        path = path.substr(4);
    }
    for (char& c : path) {
        if (c == '/') c = '\\';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    while (!path.empty() && (path.back() == '\\' || path.back() == '/')) {
        path.pop_back();
    }
    return path;
}

}  // namespace

bool SameFolderPath(const std::string& lhs, const std::string& rhs) {
    return ComparableFolderPath(lhs) == ComparableFolderPath(rhs);
}

std::string NormalizeExtension(std::string extension) {
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!extension.empty() && extension.front() != '.') extension.insert(extension.begin(), '.');
    return extension;
}

void WaitSlot::Request(View view, std::string path, uint64_t generation) {
    request_.view = view;
    request_.path = std::move(path);
    request_.generation = generation;
}

void WaitSlot::Clear() {
    request_ = Target{};
}

bool WaitSlot::Matches(View view, const std::string& path, uint64_t generation) const {
    if (!Pending() || view == View::None) return false;
    if (request_.view != view) return false;
    if (request_.generation != generation) return false;
    return SameFolderPath(request_.path, path);
}

bool WaitSlot::Accept(View view, const std::string& path, uint64_t generation) {
    if (!Matches(view, path, generation)) return false;
    Clear();
    return true;
}

}  // namespace aura::folder_autoplay
