// Shared playlist import UI. The worker publishes data only. Both frame paths
// consume it here, but the ImGui result opens only during visible rendering.
static std::string FormatReaperImportResultMessage(const Database::PlaylistImportResult& result,
                                                   const std::string& playlistName,
                                                   bool success) {
    std::ostringstream msg;
#ifdef _WIN32
    if (success) {
        msg << "Imported REAPER MediaDB/FileList into Harken Search.\n\n"
            << "Playlist: " << playlistName << "\n";
    } else {
        msg << "REAPER MediaDB/FileList import failed.";
        if (!result.error.empty()) msg << "\n\n" << result.error;
        msg << "\n\n";
    }
    msg << "Parsed FILE rows: " << result.parsedFiles << "\n"
        << "Unique paths: " << result.uniqueFiles << "\n"
        << "Duplicate FILE rows: " << result.duplicateInputFiles << "\n"
        << "Imported into current Harken Search DB: " << result.indexedFiles << "\n"
        << "Usable in current Harken Search DB: " << result.matchedFiles << "\n"
        << "Added to playlist: " << result.addedFiles << "\n"
        << "Missing/unusable paths: " << result.missingFiles << "\n"
        << "Missing on disk: " << result.missingOnDiskFiles << "\n"
        << "Unsupported files: " << result.unsupportedFiles << "\n"
        << "Failed DB imports: " << result.failedIndexFiles;
#else
    if (success) {
        msg << L(PL_ReaperImported) << "  " << playlistName;
    } else {
        msg << L(PL_ReaperFailed);
        if (!result.error.empty()) {
            msg << "\n" << (result.error == "no FILE records found in Reaper file list"
                ? L(PL_ReaperEmpty) : result.error.c_str());
        }
    }
    char counts[512];
    std::snprintf(counts, sizeof(counts), L(PL_ReaperSummaryFmt),
                  result.parsedFiles, result.duplicateInputFiles, result.indexedFiles,
                  result.addedFiles, result.missingOnDiskFiles, result.unsupportedFiles,
                  result.failedIndexFiles);
    msg << "\n\n" << counts;
#endif
    return msg.str();
}

static void PumpReaperFileListImportResult(AppState& state) {
    if (!state.reaperImportResultReady.exchange(false, std::memory_order_acq_rel)) return;

    Database::PlaylistImportResult result;
    std::string playlistName;
    {
        std::lock_guard<std::mutex> lk(state.reaperImportResultMutex);
        result = state.reaperImportResult_;
        playlistName = state.reaperImportPlaylistName_;
    }

    const bool success = result.playlistId > 0 && result.error.empty();
    if (success) {
#ifdef __APPLE__
        // The worker wrote through its own connection. Invalidate the UI
        // connection's cached total and tab snapshots before opening the list.
        state.database.bumpDataRevision();
#endif
        state.playlists = state.database.getAllPlaylists();
        if (std::find(state.settings.playlistQuickBarOrder.begin(),
                      state.settings.playlistQuickBarOrder.end(),
                      result.playlistId) == state.settings.playlistQuickBarOrder.end()) {
            state.settings.playlistQuickBarOrder.push_back(result.playlistId);
            SaveAppSettings(state);
        }
        ApplyPlaylistQuickBarOrder(state);
        state.database.rebuildFolderIndex();
        StartDeferredSidebarBootstrap(state, true, false);
        state.invalidateCoverWallAfterDatabaseContentChange();
        ActivatePlaylistView(state, result.playlistId, false, true);
    }

#ifdef _WIN32
    state.scanSummaryToastUntil = ImGui::GetTime() + 10.0;
    Platform::ShowMessageBox(g_hwnd,
                Utf8ToWide(FormatReaperImportResultMessage(result, playlistName, success)).c_str(),
                Lw(MB_ReaperImportTitle).c_str(), MB_OK | (success ? MB_ICONINFORMATION : MB_ICONWARNING));
#else
    // This result replaces the scan summary, even if the host is hidden.
    state.showScanDialog = false;
    ResetScanDialogResult(state);
    if (success) {
        // ActivatePlaylistView has already loaded the imported rows. A second
        // generic refresh would replace that view with All Files next frame.
        state.needsDatabaseRefresh = false;
        state.reaperImportTitlePending = true;
    }
    state.reaperImportFeedback = FormatReaperImportResultMessage(result, playlistName, success);
    state.reaperImportPopupPending = true;
#endif
}

static void DrawReaperImportResultPopup(AppState& state) {
    if (state.reaperImportFeedback.empty()) return;
    constexpr const char* popup = "##ReaperImportResult";
    if (state.reaperImportPopupPending) {
        ImGui::OpenPopup(popup);
        state.reaperImportPopupPending = false;
    }
    if (!ImGui::IsPopupOpen(popup)) {
        state.reaperImportFeedback.clear();
        return;
    }
    const ImVec2 available = ImGui::GetMainViewport()->WorkSize;
    const float width = std::min(520.f, available.x - 32.f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, available.y - 32.f));
    if (aura::ui::BeginAlertDialog(popup, L(PL_ReaperImportTitle))) {
        {
            ReadingTextScope reading;
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextUnformatted(state.reaperImportFeedback.c_str());
            ImGui::PopTextWrapPos();
            if (aura::ui::ActionButton(L(OK), ImVec2(120.f, 0)) ||
                (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape))) {
                ImGui::CloseCurrentPopup();
                state.reaperImportFeedback.clear();
            }
        }
        aura::ui::EndAlertDialog();
    }
}
