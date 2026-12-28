// Exercise the real sidebar workflow with one queued and one in-flight result.
#include <future>
#include <iostream>
#include <string>
#include <vector>

namespace aura::folder_tree { enum class PathMode { Default }; }
using Playlist = int;
struct FolderInfo { std::vector<int> subfolders; };

std::promise<void> counting, resumeReads, playlistsDone, foldersDone;
auto resumed = resumeReads.get_future().share();

struct Database {
    std::vector<Playlist> rows{1};
    bool reader = false;

    bool isOpen() const { return true; }
    bool openReadOnly(const std::string&) { reader = true; return true; }

    std::vector<Playlist> getAllPlaylists(bool counts = true) const {
        if (reader && counts) {
            // Metadata is already queued. Hold the old counts until after the write.
            playlistsDone.set_value_at_thread_exit();
            counting.set_value();
            resumed.wait();
        }
        return rows;
    }

    FolderInfo getFolderHierarchyFromIndex(aura::folder_tree::PathMode) const {
        foldersDone.set_value_at_thread_exit();
        resumed.wait();
        return {{42}};
    }
    FolderInfo getFolderHierarchy(aura::folder_tree::PathMode) const { return {}; }
};

struct AppState {
    Database database;
    std::string currentDbPathUtf8 = "test.db";
    struct { aura::folder_tree::PathMode folderTreePathMode{}; } settings;
    std::vector<Playlist> playlists;
    std::string folderSearchHits, folderSearchDirectHits, folderSearchExpandPaths, lastFolderSearch;
    FolderInfo folders;
    void setFolderHierarchy(FolderInfo tree, const std::string&) { folders = std::move(tree); }
};

#include "DeferredSidebarBootstrapWorkflow.cpp"

int main() {
    using namespace aura::sidebar_bootstrap;
    AppState state;
    StartDeferredSidebarBootstrap(state);
    counting.get_future().wait();
    state.database.rows.push_back(2);
    ReloadPlaylistsAfterWrite(state);
    const bool fresh = state.playlists == state.database.rows && !ArePlaylistsLoading();
    Pump(state);
    const bool keptAfterQueuedMetadata = state.playlists == state.database.rows;
    resumeReads.set_value();
    playlistsDone.get_future().wait();
    foldersDone.get_future().wait();
    Pump(state);
    if (!fresh || !keptAfterQueuedMetadata || state.playlists != state.database.rows) {
        std::cerr << "The confirmed playlist was lost during sidebar startup\n";
        return 1;
    }
    if (IsFolderTreeLoading() || state.folders.subfolders != std::vector<int>{42}) {
        std::cerr << "The independent folder tree was lost\n";
        return 2;
    }
}
