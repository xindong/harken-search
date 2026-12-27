#include "plugins/PluginStore.h"

#include "platform/filesystem.h"
#include "platform/plugin_module.h"

#include <algorithm>
#include <random>
#include <utility>

namespace harken::plugins {
namespace {

namespace files = Platform::FileSystem;

std::vector<std::string> FolderNames(const std::string& path) {
    std::vector<std::string> names;
    files::DirectoryIterator entries;
    files::DirectoryEntry entry;
    if (!entries.Open(path, false, true)) return names;
    while (entries.Next(entry) == files::DirectoryReadStatus::Entry)
        if (entry.isDirectory) names.push_back(entry.pathUtf8.substr(path.size() + 1));
    return names;
}

// "1.2.3-0a1b2c3d"
std::optional<Version> InstalledVersion(const std::string& name) {
    const auto dash = name.find('-');
    if (dash == std::string::npos || name.size() - dash != 9) return std::nullopt;
    return ParseVersion(std::string_view(name).substr(0, dash));
}

bool IsInstalledFolder(const std::string& folder) {
    const auto slash = folder.find('/');
    return slash != std::string::npos && IsPluginId(std::string_view(folder).substr(0, slash)) &&
           IsPluginFileName(folder) && InstalledVersion(folder.substr(slash + 1));
}

bool Contains(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

}

Store::Store(std::string root, Trust trust) : root_(std::move(root)), trust_(std::move(trust)) {}

std::string Store::Path(const std::string& installed) const { return root_ + "/" + installed; }

Checked Store::Check(const std::string& installed) const {
    auto checked = CheckFolder(Path(installed), trust_);
    // The folder name is what is registered; a manifest that says otherwise is not that plugin.
    if (checked.problem == Problem::None &&
        installed != checked.manifest.id + "/" + checked.manifest.version.Text() + "-" + checked.fingerprint)
        checked.problem = Problem::Broken;
    return checked;
}

std::optional<Manifest> Store::Describe(const std::string& installed) const {
    return ParseManifest(ReadText(installed, "plugin.json"));
}

std::string Store::ReadText(const std::string& installed, const std::string& file) const {
    return files::ReadBinaryFileIfSizeAtMost(std::filesystem::u8path(Path(installed) + "/" + file), 256 * 1024).value_or("");
}

void Store::CleanUp() const {
    if constexpr (Platform::PluginModule::inProcess)
        Platform::PluginModule::WatchCrashes(root_, root_ + "/crashed.txt");
    if (!files::IsDirectoryNoFollow(root_) || !Platform::PluginModule::SecureFolder(root_)) return;
    files::RemoveAll(root_ + "/.staging");
    std::vector<std::string> left;
    for (const auto& folder : Removed())
        if (!files::RemoveAll(Path(folder)) || files::Exists(Path(folder))) left.push_back(folder);
    SaveRemoved(left);
}

std::vector<std::string> Store::FoldersOf(const std::string& id) const {
    std::vector<std::string> folders;
    for (const auto& name : FolderNames(root_ + "/" + id))
        if (IsInstalledFolder(id + "/" + name)) folders.push_back(id + "/" + name);
    return folders;
}

std::vector<std::string> Store::List() const {
    const auto removed = Removed();
    std::vector<std::string> installed;
    for (const auto& id : FolderNames(root_)) {
        if (!IsPluginId(id)) continue;
        // More than one is only possible when Harken was killed halfway through an update.
        std::string best;
        Version bestVersion;
        for (const auto& folder : FoldersOf(id)) {
            const auto version = *InstalledVersion(folder.substr(id.size() + 1));
            if (Contains(removed, folder) || (!best.empty() && version < bestVersion)) continue;
            best = folder;
            bestVersion = version;
        }
        if (!best.empty()) installed.push_back(best);
    }
    std::sort(installed.begin(), installed.end());
    return installed;
}

Store::Staged Store::Stage(const std::string& package) const {
    Staged staged;
    if (!files::EnsureDirectoryExists(root_) || !Platform::PluginModule::SecureFolder(root_)) {
        staged.checked.problem = Problem::NotWritable;
        return staged;
    }
    staged.folder = root_ + "/.staging/" + std::to_string(std::random_device{}());
    if (!files::EnsureDirectoryExists(staged.folder)) {
        staged.checked.problem = Problem::NotWritable;
        return staged;
    }
    if (Unpack(package, staged.folder)) staged.checked = CheckFolder(staged.folder, trust_);
    return staged;
}

void Store::Discard(const Staged& staged) const {
    if (!staged.folder.empty()) files::RemoveAll(staged.folder);
}

std::string Store::Commit(const Staged& staged) const {
    const auto& manifest = staged.checked.manifest;
    if (staged.checked.problem != Problem::None) return {};
    const auto folder = manifest.id + "/" + manifest.version.Text() + "-" + staged.checked.fingerprint;
    const bool there = files::Exists(Path(folder)) && Check(folder).problem == Problem::None; // the very same files
    if (!there) {
        // A damaged copy is moved out of the way; it goes with the staging folder.
        if (files::Exists(Path(folder)) && !files::Rename(Path(folder), staged.folder + "-old")) return {};
        if (!files::EnsureDirectoryExists(Path(manifest.id)) || !files::Rename(staged.folder, Path(folder))) return {};
    }
    auto removed = Removed();
    removed.erase(std::remove(removed.begin(), removed.end(), folder), removed.end());
    for (const auto& other : FoldersOf(manifest.id))
        if (other != folder && !Contains(removed, other)) removed.push_back(other);
    if (!SaveRemoved(removed)) {
        if (!there) files::Rename(Path(folder), staged.folder); // or the next start would prefer it
        return {};
    }
    if (there) Discard(staged);
    return folder;
}

bool Store::Remove(const std::string& id) const {
    auto removed = Removed();
    for (const auto& folder : FoldersOf(id))
        if (!Contains(removed, folder)) removed.push_back(folder);
    return SaveRemoved(removed);
}

void Store::NoteRisk(const std::string& installed) const {
    files::StreamWriter file;
    if (file.Open(root_ + "/crashed.txt", false, true)) file.Write(installed);
}

void Store::ClearRisk() const { files::RemoveFile(root_ + "/crashed.txt"); }

std::string Store::TakeRisk() const {
    auto folder = files::ReadBinaryFileIfSizeAtMost(std::filesystem::u8path(root_ + "/crashed.txt"), 1024).value_or("");
    ClearRisk();
    // The crash handler names the library, "<id>/<version>-<fingerprint>/win-x64/name.dll".
    const auto id = folder.find('/');
    if (id != std::string::npos) folder = folder.substr(0, folder.find('/', id + 1));
    return IsInstalledFolder(folder) ? folder : std::string{};
}

std::vector<std::string> Store::Removed() const {
    std::vector<std::string> folders;
    const auto text = files::ReadBinaryFileIfSizeAtMost(std::filesystem::u8path(root_ + "/removed.txt"), 64 * 1024);
    if (!text) return folders;
    std::size_t begin = 0;
    while (begin < text->size()) {
        const auto end = std::min(text->find('\n', begin), text->size());
        auto folder = text->substr(begin, end - begin);
        if (IsInstalledFolder(folder)) folders.push_back(std::move(folder));
        begin = end + 1;
    }
    return folders;
}

bool Store::SaveRemoved(const std::vector<std::string>& folders) const {
    const auto path = root_ + "/removed.txt";
    if (folders.empty()) return !files::Exists(path) || files::RemoveFile(path);
    std::string text;
    for (const auto& folder : folders) text += folder + "\n";
    files::StreamWriter file;
    return file.Open(path + ".new", false, true) && file.Write(text) && file.CloseChecked() &&
           files::AtomicFileReplace(path, path + ".new");
}

}
