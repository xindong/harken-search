#include "platform/file_watcher.h"

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using Event = FileSystemWatcher::FileEvent;
using Type = FileSystemWatcher::EventType;
using namespace std::chrono_literals;

int main() {
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto sandbox = fs::temp_directory_path() / ("harken-library-watch-" + std::to_string(suffix));
    fs::create_directory(sandbox);
    const auto root = sandbox / "library";
    const auto offline = sandbox / "offline";
    fs::create_directory(root);

    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Event> events;
    FileSystemWatcher watcher;
    watcher.setCoalesceWindowMs(100);
    watcher.setEventCallback([&](const Event& event) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(event);
        changed.notify_all();
    });
    const auto waitFor = [&](Type type, const fs::path& path, const char* label, bool allowAdded = false) {
        std::unique_lock<std::mutex> lock(mutex);
        const auto match = [&](const Event& event) {
            return event.path == path.string() &&
                   (event.type == type || (allowAdded && event.type == Type::FileAdded));
        };
        const bool found = changed.wait_for(lock, 4s, [&] {
            return std::any_of(events.begin(), events.end(), match);
        });
        if (found) events.erase(std::remove_if(events.begin(), events.end(), match), events.end());
        std::cout << label << ": " << (found ? "ok" : "missing") << std::endl;
        return found;
    };

    const auto verify = [&] {
        if (!watcher.addWatchDirectory(root.string()) || !watcher.start()) return false;
        std::this_thread::sleep_for(500ms);
        const auto mainFile = root / "sample.wv";
        const auto original = root / "original.wav";
        const auto renamed = root / "renamed.wav";
        const auto sidecar = root / "sample.wvc";
        std::ofstream(mainFile) << "hybrid";
        if (!waitFor(Type::FileAdded, mainFile, "main file creation")) return false;
        std::ofstream(original) << "audio";
        if (!waitFor(Type::FileAdded, original, "WAV creation")) return false;
        fs::rename(original, renamed);
        if (!waitFor(Type::FileDeleted, original, "rename removes old path") ||
            !waitFor(Type::FileAdded, renamed, "rename adds new path")) return false;
        fs::remove(renamed);
        if (!waitFor(Type::FileDeleted, renamed, "WAV removal")) return false;
        std::ofstream(sidecar) << "correction";
        if (!waitFor(Type::FileAdded, sidecar, "sidecar creation")) return false;
        std::ofstream(sidecar, std::ios::app) << "updated";
        if (!waitFor(Type::FileModified, sidecar, "sidecar update", true)) return false;
        const auto replacement = root / "replacement.tmp";
        std::ofstream(replacement) << "replacement";
        fs::rename(replacement, sidecar);
        if (!waitFor(Type::FileAdded, sidecar, "atomic sidecar replacement")) return false;
        fs::remove(sidecar);
        if (!waitFor(Type::FileDeleted, sidecar, "sidecar removal")) return false;
        fs::rename(root, offline);
        std::this_thread::sleep_for(700ms);
        fs::create_directory(root);
        std::ofstream(root / "already-present.wav") << "audio while offline";
        if (!waitFor(Type::NeedRescan, root, "replaced root requests one root rescan")) return false;
        const auto after = root / "after-recovery.wav";
        std::ofstream(after) << "recovered";
        return waitFor(Type::FileAdded, after, "post-recovery event");
    };

    const bool passed = verify();
    watcher.stop();
    fs::remove_all(sandbox);
    return passed ? 0 : 1;
}
