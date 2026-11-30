// Existing native specialty UI, hosted by the settings action dialog.
// Five tool blocks: each owns one heading and one action row, so cleanup,
// rebuild and cache actions cannot be mistaken for one flat button list.
// Cleanup and cover rebuild keep a permanently reserved status row, so
// starting or cancelling a run never moves the buttons below it.
                    {
                    const float statusH = 22.0f;
                    const float cancelW = 96.0f;
                    const float actionGap = 8.0f;
                    // Action height follows the live frame height (font + vertical
                    // padding). A fixed 28px only fits smaller scales; at 18px font
                    // with 8px padding the missing space is eaten by the top padding
                    // and the label slides to the bottom edge.
                    const float actionH = ImGui::GetFrameHeight();
                    const float availW = ImGui::GetContentRegionAvail().x;
                    const float actionW = std::min(200.0f, std::max(120.0f, availW * 0.45f));
                    // Progress + cancel share the reserved row: the bar keeps the
                    // width the cancel button leaves, and an idle run leaves the
                    // same row empty instead of collapsing the layout.
                    auto drawStatusRow = [&](bool active, float fraction, const char* text,
                                             const char* cancelLabel, auto& cancelFlag,
                                             const char* cancelId) {
                        if (!active) {
                            ImGui::Dummy(ImVec2(availW, statusH));
                            return;
                        }
                        const float barW = std::max(80.0f, availW - cancelW - actionGap);
                        // The label sits over both the teal fill and the empty track,
                        // so pick a readable ink per side instead of one shared colour.
                        DrawUnifiedProgressBar(fraction, ImVec2(barW, statusH), text, true);
                        ImGui::SameLine(0.0f, actionGap);
                        if (aura::ui::ActionButton(cancelLabel, ImVec2(cancelW, statusH),
                                                   aura::ui::ButtonVariant::Quiet)) {
                            cancelFlag = true;
                        }
                        su::Observe(cancelId);
                    };

                    heading(L(Main_HealthCenterTitle));
                    su::Observe("maint-group-health");
                    static RepairCenterSnapshot s_repairSnapshot;
                    static bool s_repairSnapshotReady = false;
                    if (aura::ui::ActionButton(L(Main_RefreshHealthBtn), ImVec2(actionW, actionH))) {
                        s_repairSnapshot = state.database.getRepairCenterSnapshot();
                        s_repairSnapshotReady = true;
                    }
                    su::Observe("maint-health-refresh");
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Main_RefreshHealthHint));
                    if (s_repairSnapshotReady) {
                        const ImVec4 okColor(0.35f, 0.85f, 0.45f, 1.0f);
                        const ImVec4 warnColor(1.0f, 0.68f, 0.22f, 1.0f);
                        ImGui::TextColored(s_repairSnapshot.needsAttention ? warnColor : okColor,
                            "%s", s_repairSnapshot.needsAttention ? L(Main_NeedAttention) : L(Main_AllClear));
                        ImGui::Text(L(Main_DbFilesFmt),
                            FileBrowser::formatFileSize((int64_t)s_repairSnapshot.packageBytes).c_str(),
                            FileBrowser::formatFileSize((int64_t)s_repairSnapshot.walBytes).c_str(),
                            FileBrowser::formatFileSize((int64_t)s_repairSnapshot.shmBytes).c_str());
                        ImGui::Text(L(Main_LibRootsFmt),
                            s_repairSnapshot.libraryRootCount,
                            s_repairSnapshot.missingLibraryRootCount);
                        ImGui::Text(L(Main_WaveCacheStatsFmt),
                            s_repairSnapshot.failedWaveformRows,
                            s_repairSnapshot.pendingWaveformRows,
                            s_repairSnapshot.missingCoverThumbRows);
                        if (!s_repairSnapshot.warnings.empty()) {
                            ImGui::TextDisabled(L(Main_HealthHintLabel));
                            for (size_t i = 0; i < s_repairSnapshot.warnings.size() && i < 4; ++i) {
                                ImGui::BulletText("%s", s_repairSnapshot.warnings[i].c_str());
                            }
                        }
                        if (!s_repairSnapshot.unreachableLibraryRoots.empty()) {
                            ImGui::TextDisabled(L(Scan_NetworkLibraryUnreachable));
                            for (size_t i = 0; i < s_repairSnapshot.unreachableLibraryRoots.size() && i < 3; ++i) {
                                ImGui::BulletText("%s", s_repairSnapshot.unreachableLibraryRoots[i].c_str());
                            }
                        }
                        if (!s_repairSnapshot.missingLibraryRoots.empty()) {
                            ImGui::TextDisabled(L(Main_MissingRootsLabel));
                            for (size_t i = 0; i < s_repairSnapshot.missingLibraryRoots.size() && i < 3; ++i) {
                                ImGui::BulletText("%s", s_repairSnapshot.missingLibraryRoots[i].c_str());
                            }
                        }
                    } else {
                        ImGui::TextDisabled(L(Main_HealthExplainHint));
                    }
                    ImGui::Dummy(ImVec2(0, 6));

                    heading(L(Set_SimilarAnalysisMaintenance));
                    su::Observe("maint-group-similar");
                    const bool similarClearReady = state.database.isOpen() &&
                        !state.currentDbPathUtf8.empty() && !state.dbSwitchInProgress &&
                        !state.isScanning.load() && !state.scanCompletionPending.load() &&
                        !state.pendingPostScanSimilarityIndex.load() &&
                        !state.batchFeatureExtracting.load() &&
                        !state.cleanupInvalidRecordsActive && !state.coverRebuildActive;
                    if (editor.clearSimilarConfirm &&
                        editor.clearSimilarTarget != state.currentDbPathUtf8) {
                        editor.clearSimilarConfirm = false;
                        editor.clearSimilarTarget.clear();
                        editor.clearSimilarResult = -3;
                    }
                    ImGui::BeginDisabled(!similarClearReady || editor.clearSimilarConfirm);
                    if (aura::ui::ActionButton(L(Set_ClearSimilarAnalysis), ImVec2(actionW, actionH),
                                               aura::ui::ButtonVariant::Danger)) {
                        editor.clearSimilarTarget = state.currentDbPathUtf8;
                        editor.clearSimilarConfirm = true;
                        editor.clearSimilarResult = -2;
                    }
                    su::Observe("similar-clear-request");
                    ImGui::EndDisabled();
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearSimilarAnalysisHint));
                    if (editor.clearSimilarConfirm) {
                        const auto libraryName = GetDatabaseDisplayNameUtf8(editor.clearSimilarTarget);
                        ImGui::TextWrapped(L(Set_ClearSimilarConfirmFmt), libraryName.c_str());
                        if (HoveredForHelp()) aura::ui::Tooltip(editor.clearSimilarTarget.c_str());
                        ImGui::BeginDisabled(!similarClearReady ||
                                             editor.clearSimilarTarget != state.currentDbPathUtf8);
                        if (aura::ui::ActionButton(L(Set_ConfirmClearSimilar), ImVec2(actionW, actionH),
                                                   aura::ui::ButtonVariant::Danger)) {
                            HarkenSearch::SimilarityAnalysisStore store;
                            editor.clearSimilarResult = store.Open(editor.clearSimilarTarget)
                                ? store.ClearAll() : -1;
                            if (editor.clearSimilarResult >= 0) {
                                aura::ui::InvalidateSimilarSoundsWindow(state);
                                if (state.featureIndexStatistics)
                                    state.featureIndexStatistics->SetDatabase("", -1);
                                ++state.similarityAnalysisClearGeneration;
                                state.batchFeatureCompletionNotice.store(false);
                                state.batchFeatureProgress.store(0);
                                state.batchFeatureTotal.store(0);
                                state.batchFeatureSkipped.store(0);
                                state.batchFeatureSaved.store(0);
                                state.batchFeatureResults.Reset(0);
                                state.showSimilarAnalysisReport = false;
                                state.showPostScanSimilarityIndexNotice = false;
                                {
                                    std::lock_guard<std::mutex> lock(state.batchFeatureResultMutex);
                                    state.batchFeatureResult = {};
                                }
                                DIAG_ACTION_FMT("Similarity", "ManualClear: rows=%lld",
                                    static_cast<long long>(editor.clearSimilarResult));
                            } else {
                                DIAG_ACTION_FMT("Similarity", "ManualClearFailed: %s", store.Error().c_str());
                            }
                            editor.clearSimilarConfirm = false;
                            editor.clearSimilarTarget.clear();
                        }
                        su::Observe("similar-clear-confirm");
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        if (aura::ui::ActionButton(L(Set_CancelClearSimilar), ImVec2(cancelW, actionH),
                                                   aura::ui::ButtonVariant::Quiet)) {
                            editor.clearSimilarConfirm = false;
                            editor.clearSimilarTarget.clear();
                        }
                        su::Observe("similar-clear-cancel");
                    }
                    if (editor.clearSimilarResult >= 0)
                        ImGui::Text(L(Set_ClearSimilarDoneFmt),
                                    static_cast<long long>(editor.clearSimilarResult));
                    else if (editor.clearSimilarResult == -1)
                        ImGui::TextWrapped("%s", L(Set_ClearSimilarFailed));
                    else if (editor.clearSimilarResult == -3)
                        ImGui::TextWrapped("%s", L(Set_ClearSimilarChanged));
                    ImGui::Dummy(ImVec2(0, 6));

                    heading(L(Set_GroupInvalidRecords));
                    su::Observe("maint-group-invalid");
                    ImGui::BeginDisabled(state.cleanupInvalidRecordsActive);
                    if (aura::ui::ActionButton(L(Set_CleanInvalid2), ImVec2(actionW, actionH))) {
                        if (!state.cleanupInvalidRecordsActive) {
                            state.cleanupInvalidRecordsActive = true;
                            state.cleanupInvalidRecordsCancel = false;
                            state.cleanupInvalidRecordsTotal = static_cast<int>(state.database.getFileCount());
                            state.cleanupInvalidRecordsProgress = 0;
                            std::thread([&state]() {
                                (void)state.database.cleanupMissingFiles(
                                    [&state](int cur, int tot, const std::string&, bool) {
                                        state.cleanupInvalidRecordsProgress = cur;
                                        state.cleanupInvalidRecordsTotal = tot;
                                    },
                                    &state.cleanupInvalidRecordsCancel);
                                state.cleanupInvalidRecordsActive = false;
                                state.needsDatabaseRefresh = true;
                            }).detach();
                        }
                    }
                    su::Observe("maint-clean");
                    ImGui::EndDisabled();
                    {
                        const bool cleaning = state.cleanupInvalidRecordsActive;
                        const int prog = state.cleanupInvalidRecordsProgress.load(std::memory_order_relaxed);
                        const int tot = state.cleanupInvalidRecordsTotal.load(std::memory_order_relaxed);
                        char buf[128];
                        // Total is sampled once when the run starts; clamp the
                        // percentage so a growing library never shows over 100%.
                        const int percent = tot > 0 ? (int)((int64_t)prog * 100 / tot) : 0;
                        snprintf(buf, sizeof(buf), L(Set_CleanProgressFmt), std::min(100, percent),
                                 prog, tot);
                        drawStatusRow(cleaning, (tot > 0) ? (float)prog / (float)tot : 0.0f, buf,
                                      L(Set_CancelClean), state.cleanupInvalidRecordsCancel,
                                      "maint-clean-cancel");
                    }
                    ImGui::Dummy(ImVec2(0, 6));

                    heading(L(Set_GroupCoverIndex));
                    su::Observe("maint-group-cover");
                    ImGui::BeginDisabled(state.coverRebuildActive);
                    if (aura::ui::ActionButton(L(Set_RebuildCoverIndex), ImVec2(actionW, actionH))) {
                        state.audioEngine.stop();
                        ForceCoverWallReload(state);
                        StartCoverRebuild(state);
                    }
                    su::Observe("maint-cover-rebuild");
                    ImGui::EndDisabled();
                    {
                        const bool rebuilding = state.coverRebuildActive;
                        float progress = state.coverRebuildTotal > 0
                            ? (float)state.coverRebuildProgress / (float)state.coverRebuildTotal : 0.0f;
                        char buf[128];
                        snprintf(buf, sizeof(buf), L(Scan_ProgressCountFmt),
                                 (long long)state.coverRebuildProgress, (long long)state.coverRebuildTotal,
                                 state.coverRebuildFound);
                        drawStatusRow(rebuilding, progress, buf, L(Set_CancelRebuild),
                                      state.coverRebuildCancel, "maint-cover-cancel");
                    }
                    ImGui::Dummy(ImVec2(0, 6));

                    heading(L(Set_WaveCache));
                    su::Observe("maint-group-wave");
                    static int s_detailPurged = -1, s_miniPurged = -1;
                    if (aura::ui::ActionButton(L(Set_ClearDetailCache), ImVec2(actionW, actionH), aura::ui::ButtonVariant::Danger)) {
                        s_detailPurged = state.database.purgeAllWaveformDetail();
                        DIAG_ACTION_FMT("Database", "ManualPurgeWaveformDetail: rows=%d", s_detailPurged);
                    }
                    su::Observe("maint-clear-detail");
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearDetailHint));
                    if (s_detailPurged >= 0) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.3f,0.8f,0.3f,1), L(Set_ClearedN), s_detailPurged);
                    }
                    if (aura::ui::ActionButton(L(Set_ClearMiniCache), ImVec2(actionW, actionH), aura::ui::ButtonVariant::Danger)) {
                        s_miniPurged = state.database.purgeAllMiniWaveform();
                        DIAG_ACTION_FMT("Database", "ManualPurgeMiniWaveform: rows=%d", s_miniPurged);
                    }
                    su::Observe("maint-clear-mini");
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearMiniHint));
                    if (s_miniPurged >= 0) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.3f,0.8f,0.3f,1), L(Set_ClearedN), s_miniPurged);
                    }
                    }


if (aura::ui::RenderRelinkTool(state)) RefreshSearchResults(state, true);
