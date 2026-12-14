// Existing native specialty UI, hosted by the settings action dialog.
// Cleanup and cover rebuild keep a reserved status row so starting or
// cancelling a run never moves the buttons below it.
                    {
                    const float statusH = std::max(22.0f, ImGui::GetFrameHeight());
                    const float cancelW = 96.0f;
                    const float actionGap = 8.0f;
                    // Action height follows the live frame height (font + vertical
                    // padding). A fixed 28px only fits smaller scales; at 18px font
                    // with 8px padding the missing space is eaten by the top padding
                    // and the label slides to the bottom edge.
                    const float actionH = ImGui::GetFrameHeight();
                    const float availW = ImGui::GetContentRegionAvail().x;
                    const char* relinkLabel = L(Relink_OpenWindowBtn);
                    const float relinkLabelW = ImGui::CalcTextSize(relinkLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                    const float preferredActionW = std::min(200.0f, std::max(120.0f, availW * 0.45f));
                    const float actionW = std::min(availW, std::max(preferredActionW, relinkLabelW));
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
#ifdef __APPLE__
                    ImGui::TextWrapped("%s", L(Main_HealthExplainHint));
#endif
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
                    }
#ifndef __APPLE__
                    else {
                        ImGui::TextDisabled(L(Main_HealthExplainHint));
                    }
#endif
                    ImGui::Dummy(ImVec2(0, 6));

                    heading(L(Set_SimilarAnalysisMaintenance));
                    su::Observe("maint-group-similar");
#ifdef __APPLE__
                    ImGui::TextWrapped("%s", L(Set_ClearSimilarAnalysisHint));
#endif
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
                    const auto fitClearAction = [](const char* label, const ImVec2& minimum,
                                                   float available, std::string& wrapped) {
                        const ImVec2 size = aura::ui::FittedActionButtonSize(label, minimum);
                        if (size.x <= available) return size;
                        const float wrapWidth = std::max(1.0f,
                            std::floor(available - ImGui::GetStyle().FramePadding.x * 2.0f));
                        const char* end = ImGui::FindRenderedTextEnd(label);
                        for (const char* lineStart = label; lineStart < end;) {
                            const char* lineEnd = ImGui::GetFont()->CalcWordWrapPosition(
                                ImGui::GetFontSize(), lineStart, end, wrapWidth);
                            wrapped.append(lineStart, lineEnd);
                            lineStart = ImTextCalcWordWrapNextLineStart(lineEnd, end);
                            if (lineStart < end) wrapped.push_back('\n');
                        }
                        wrapped += "###";
                        wrapped += label;
                        return aura::ui::FittedActionButtonSize(wrapped.c_str(),
                            ImVec2(std::min(minimum.x, available), minimum.y));
                    };
                    std::string clearWrapped;
                    const ImVec2 clearSize = fitClearAction(L(Set_ClearSimilarAnalysis), ImVec2(actionW, actionH),
                        ImGui::GetContentRegionAvail().x, clearWrapped);
                    ImGui::BeginDisabled(!similarClearReady || editor.clearSimilarConfirm);
                    if (aura::ui::ActionButton(clearWrapped.empty() ? L(Set_ClearSimilarAnalysis) : clearWrapped.c_str(), clearSize,
                                               aura::ui::ButtonVariant::Danger)) {
                        editor.clearSimilarTarget = state.currentDbPathUtf8;
                        editor.clearSimilarConfirm = true;
                        editor.clearSimilarResult = -2;
                    }
                    su::Observe("similar-clear-request");
                    ImGui::EndDisabled();
#ifndef __APPLE__
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearSimilarAnalysisHint));
#endif
                    if (editor.clearSimilarConfirm) {
                        const auto libraryName = GetDatabaseDisplayNameUtf8(editor.clearSimilarTarget);
                        ImGui::TextWrapped(L(Set_ClearSimilarConfirmFmt), libraryName.c_str());
                        if (HoveredForHelp()) aura::ui::Tooltip(editor.clearSimilarTarget.c_str());
                        const float actionsWidth = ImGui::GetContentRegionAvail().x;
                        std::string confirmWrapped;
                        const ImVec2 confirmSize = fitClearAction(L(Set_ConfirmClearSimilar), ImVec2(actionW, actionH),
                            actionsWidth, confirmWrapped);
                        ImGui::BeginDisabled(!similarClearReady ||
                                             editor.clearSimilarTarget != state.currentDbPathUtf8);
                        if (aura::ui::ActionButton(confirmWrapped.empty() ? L(Set_ConfirmClearSimilar) : confirmWrapped.c_str(), confirmSize,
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
                        std::string cancelWrapped;
                        const ImVec2 cancelSize = fitClearAction(L(Set_CancelClearSimilar), ImVec2(cancelW, actionH),
                            actionsWidth, cancelWrapped);
                        const bool actionsFit = confirmSize.x + ImGui::GetStyle().ItemSpacing.x + cancelSize.x <= actionsWidth;
                        if (actionsFit) ImGui::SameLine();
                        if (aura::ui::ActionButton(cancelWrapped.empty() ? L(Set_CancelClearSimilar) : cancelWrapped.c_str(), cancelSize,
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

#ifdef _WIN32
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
#endif

#ifdef __APPLE__
                    heading(L(Set_GroupInvalidRecords));
                    su::Observe("maint-group-invalid");
                    ImGui::TextWrapped("%s", L(Set_CleanInvalidDescription));
                    const bool cleaning = IsMissingRecordsCleanupActive(state);
                    const bool canClean = state.database.isOpen() && !state.dbSwitchInProgress &&
                        !state.isScanning.load() && !state.scanCompletionPending.load() &&
                        !state.coverRebuildActive;
                    ImGui::BeginDisabled(!canClean);
                    if (aura::ui::ActionButton(L(Set_CleanInvalid2), ImVec2(actionW, actionH))) {
                        BeginCleanMissingCountProbe(state);
                        ImGui::OpenPopup(L(Misc_CleanGlobalMissingConfirmTitle));
                    }
                    su::Observe("maint-clean");
                    ImGui::EndDisabled();
                    RenderCleanMissingConfirmDialog(state, true);

                    const int checked = state.scanProgress.load(std::memory_order_relaxed);
                    const int total = state.scanTotal.load(std::memory_order_relaxed);
                    const float fraction = total > 0
                        ? std::clamp(static_cast<float>(checked) / total, 0.0f, 1.0f) : 0.0f;
                    char progressLabel[128];
                    snprintf(progressLabel, sizeof(progressLabel), L(Set_CleanProgressFmt),
                             static_cast<int>(fraction * 100.0f), checked, total);
                    bool cancelRequested = false;
                    drawStatusRow(cleaning, fraction, progressLabel, L(Set_CancelClean),
                                  cancelRequested, "maint-clean-cancel");
                    if (cancelRequested) state.requestCancelScanTask();
                    ImGui::Dummy(ImVec2(0, 6));
#endif

                    heading(L(Set_GroupCoverIndex));
                    su::Observe("maint-group-cover");
                    bool canRebuildCover = !state.coverRebuildActive;
#ifdef __APPLE__
                    ImGui::TextWrapped("%s", L(Set_RebuildCoverDescription));
                    canRebuildCover = canRebuildCover && !IsMissingRecordsCleanupActive(state);
#endif
                    ImGui::BeginDisabled(!canRebuildCover);
                    if (aura::ui::ActionButton(L(Set_RebuildCoverIndex), ImVec2(actionW, actionH))) {
                        state.audioEngine.stop();
                        ForceCoverWallReload(state);
                        StartCoverRebuild(state);
                    }
                    su::Observe("maint-cover-rebuild");
                    ImGui::EndDisabled();
                    {
                        const bool rebuilding = state.coverRebuildActive;
                        const auto scanned = state.coverRebuildProgress;
                        const auto total = state.coverRebuildTotal;
                        const double progress = total > 0
                            ? std::clamp(static_cast<double>(scanned) / total, 0.0, 1.0) : 0.0;
                        char counts[128];
                        snprintf(counts, sizeof(counts), L(Scan_ProgressCountFmt),
                                 static_cast<long long>(scanned), static_cast<long long>(total),
                                 state.coverRebuildFound);
                        char label[144];
                        snprintf(label, sizeof(label), "%d%%  %s",
                                 static_cast<int>(progress * 100.0), counts);
                        drawStatusRow(rebuilding, progress, label, L(Set_CancelRebuild),
                                      state.coverRebuildCancel, "maint-cover-cancel");
                    }
                    ImGui::Dummy(ImVec2(0, 6));

                    const auto drawWaveCache = [&] {
                        heading(L(Set_WaveCache));
                        su::Observe("maint-group-wave");
                        static int s_detailPurged = -1, s_miniPurged = -1;
#ifdef __APPLE__
                        ImGui::TextWrapped("%s", L(Set_ClearDetailHint));
#endif
                        if (aura::ui::ActionButton(L(Set_ClearDetailCache), ImVec2(actionW, actionH), aura::ui::ButtonVariant::Danger)) {
                            s_detailPurged = state.database.purgeAllWaveformDetail();
                            DIAG_ACTION_FMT("Database", "ManualPurgeWaveformDetail: rows=%d", s_detailPurged);
                        }
                        su::Observe("maint-clear-detail");
#ifndef __APPLE__
                        if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearDetailHint));
#endif
                        if (s_detailPurged >= 0) {
                            ImGui::SameLine();
                            ImGui::TextColored(ImVec4(0.3f,0.8f,0.3f,1), L(Set_ClearedN), s_detailPurged);
                        }
#ifdef __APPLE__
                        ImGui::TextWrapped("%s", L(Set_ClearMiniHint));
#endif
                        if (aura::ui::ActionButton(L(Set_ClearMiniCache), ImVec2(actionW, actionH), aura::ui::ButtonVariant::Danger)) {
                            s_miniPurged = state.database.purgeAllMiniWaveform();
                            DIAG_ACTION_FMT("Database", "ManualPurgeMiniWaveform: rows=%d", s_miniPurged);
                        }
                        su::Observe("maint-clear-mini");
#ifndef __APPLE__
                        if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearMiniHint));
#endif
                        if (s_miniPurged >= 0) {
                            ImGui::SameLine();
                            ImGui::TextColored(ImVec4(0.3f,0.8f,0.3f,1), L(Set_ClearedN), s_miniPurged);
                        }
                    };
#ifdef __APPLE__
                    drawWaveCache();
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::TextUnformatted(L(Set_ScanFailureHistory));
#else
                    heading(L(Set_ScanFailureHistory));
#endif
                    su::Observe("maint-group-scanfailures");
#ifdef __APPLE__
                    ImGui::TextWrapped("%s", L(Set_ScanFailureHistoryRetention));
#else
                    ImGui::TextDisabled("%s", L(Set_ScanFailureHistoryRetention));
#endif
                    static std::vector<HarkenSearch::ScanFailureReportSummary> s_scanFailureReports;
                    static HarkenSearch::ScanFailureReport s_scanFailureReport;
                    static int s_scanFailureSelected = -1;
                    static std::string s_scanFailureError;
                    static bool s_scanFailureExportOk = false;
                    static std::string s_scanFailureExportDetail;
                    auto scanFailureStore = HarkenSearch::ScanFailureHistoryStore(
                        HarkenSearch::DefaultScanFailureHistoryDirectory(Platform::GetAppDataDir()));
                    const auto refreshScanFailureReports = [&scanFailureStore] {
                        scanFailureStore.PruneExpired(HarkenSearch::NowUnixMilliseconds());
                        s_scanFailureReports.clear();
                        s_scanFailureReport = {};
                        s_scanFailureSelected = -1;
                        s_scanFailureError.clear();
                        s_scanFailureExportOk = false;
                        s_scanFailureExportDetail.clear();
                        if (!scanFailureStore.List(s_scanFailureReports)) s_scanFailureError = scanFailureStore.Error();
                    };
                    if (aura::ui::ActionButton(L(Set_ScanFailureHistoryOpen), ImVec2(actionW, actionH))) {
                        refreshScanFailureReports();
                        ImGui::OpenPopup("###ScanFailureHistory");
                    }
                    su::Observe("scan-failures-open");
                    const float historyWidth = std::max(360.f, std::min(620.f,
                        ImGui::GetMainViewport()->WorkSize.x - 96.f));
                    const auto fitTextToWidth = [](const std::string& text, float maxWidth) {
                        if (maxWidth <= 0.f || ImGui::CalcTextSize(text.c_str()).x <= maxWidth) return text;
                        const char* suffix = "...";
                        std::string clipped = text;
                        while (!clipped.empty()) {
                            size_t cut = clipped.size() - 1;
                            while (cut > 0 && (static_cast<unsigned char>(clipped[cut]) & 0xc0) == 0x80) --cut;
                            clipped.resize(cut);
                            if (ImGui::CalcTextSize((clipped + suffix).c_str()).x <= maxWidth) break;
                        }
                        return clipped + suffix;
                    };
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.f, 18.f));
                    // Fixed width, automatic height: the list and the detail area size
                    // themselves from this width instead of feeding a resizing loop.
                    ImGui::SetNextWindowSizeConstraints(ImVec2(historyWidth, 0.f),
                        ImVec2(historyWidth, FLT_MAX));
                    PlaceDialogInMainViewport("###ScanFailureHistory", historyWidth,
                        std::max(280.f, ImGui::GetMainViewport()->WorkSize.y - 96.f));
                    if (BeginTransientScrollbarPopupModal("###ScanFailureHistory", nullptr,
                            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                            ImGuiWindowFlags_NoSavedSettings)) {
                        ImGui::PushFont(GetUIFontEmphasis());
                        ImGui::TextUnformatted(L(Set_ScanFailureHistory));
                        ImGui::PopFont();
                        ImGui::Separator();
                        const char* failureLabels[] = {L(ScanUi_FailedPath), L(ScanUi_FailedRead), L(ScanUi_FailedEmpty),
                                                       L(ScanUi_FailedSave), L(ScanUi_FailedOther)};
                        const auto categoryLabel = [&failureLabels](int category) {
                            return failureLabels[category >= 0 && category < 5 ? category : 4];
                        };
                        if (!s_scanFailureError.empty()) {
                            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
                            ImGui::TextWrapped("%s", s_scanFailureError.c_str());
                            ImGui::PopTextWrapPos();
                        } else if (s_scanFailureReports.empty()) {
                            ImGui::TextDisabled("%s", L(Set_ScanFailureHistoryEmpty));
                        } else {
                            if (BeginTransientScrollbarChild("##ScanFailureReportList", ImVec2(0, 136))) {
                                for (size_t i = 0; i < s_scanFailureReports.size(); ++i) {
                                    const auto& summary = s_scanFailureReports[i];
                                    char failedCount[64];
                                    std::snprintf(failedCount, sizeof(failedCount), L(Main_FailedFmt), summary.failed);
                                    std::string row = HarkenSearch::FormatScanFailureReportTime(summary.finishedAtMs);
                                    const std::string tail = u8"  ·  " + std::string(failedCount);
                                    // Only the folder name is shown; the full path stays in the tooltip.
                                    std::string folderName;
                                    if (!summary.folder.empty()) {
                                        folderName = std::filesystem::u8path(summary.folder).filename().u8string();
                                        if (folderName.empty()) folderName = summary.folder;
                                    }
                                    const float folderWidth = ImGui::GetContentRegionAvail().x -
                                        ImGui::CalcTextSize(row.c_str()).x - ImGui::CalcTextSize(tail.c_str()).x - ImGui::GetStyle().ScrollbarSize - 24.f;
                                    const auto folder = folderName.empty()
                                        ? std::string{} : fitTextToWidth(folderName, folderWidth);
                                    if (!folder.empty()) row += u8"  ·  " + folder;
                                    row += tail;
                                    ImGui::PushID(static_cast<int>(i));
                                    if (ImGui::Selectable(row.c_str(), s_scanFailureSelected == static_cast<int>(i))) {
                                        s_scanFailureSelected = static_cast<int>(i);
                                        s_scanFailureReport = {};
                                        if (!scanFailureStore.Load(summary.id, s_scanFailureReport)) {
                                            s_scanFailureReport = {};
                                            s_scanFailureError = L(Set_ScanFailureHistoryOpenFailed);
                                        }
                                    }
                                    if (!summary.folder.empty() && ImGui::IsItemHovered()) {
                                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.f, 8.f));
                                        ImGui::BeginTooltip();
                                        ImGui::PushTextWrapPos(520.f);
                                        ImGui::TextUnformatted(summary.folder.c_str());
                                        ImGui::PopTextWrapPos();
                                        ImGui::EndTooltip();
                                        ImGui::PopStyleVar();
                                    }
                                    if (i == 0) su::Observe("scan-failures-row-0");
                                    ImGui::PopID();
                                }
                            }
                            ImGui::EndChild();
                        }
                        if (s_scanFailureError.empty() && !s_scanFailureReports.empty()) {
                            ImGui::Spacing();
                            if (s_scanFailureSelected < 0) {
                                ImGui::TextDisabled("%s", L(Set_ScanFailureHistorySelect));
                            } else {
                                const auto& report = s_scanFailureReport;
                                ImGui::Text("%s", HarkenSearch::FormatScanFailureReportTime(report.finishedAtMs).c_str());
                                if (report.durationMs >= 0) {
                                    ImGui::SameLine();
                                    ImGui::TextDisabled("%s", FormatDurationMsCompact(report.durationMs).c_str());
                                }
                                std::string folders;
                                for (const auto& folder : report.folders) {
                                    if (!folders.empty()) folders += "  +  ";
                                    folders += folder;
                                }
                                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
                                if (!folders.empty()) ImGui::TextWrapped("%s", folders.c_str());
                                for (size_t i = 0; i < report.categoryCounts.size(); ++i) {
                                    if (report.categoryCounts[i] <= 0) continue;
                                    ImGui::Text("%s  %d", failureLabels[i], report.categoryCounts[i]);
                                }
                                ImGui::PopTextWrapPos();
                                if (BeginTransientScrollbarChild("##ScanFailureReportDetail", ImVec2(0, 150))) {
                                    for (size_t i = 0; i < report.entries.size(); ++i) {
                                        const auto& entry = report.entries[i];
                                        ImGui::PushID(static_cast<int>(i));
                                        const auto row = fitTextToWidth(
                                            HarkenSearch::ScanFailureRowLabel(entry.message,
                                                categoryLabel(static_cast<int>(entry.category)), entry.count),
                                            ImGui::GetContentRegionAvail().x);
                                        if (ImGui::TreeNodeEx("##failure", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", row.c_str())) {
                                            if (i == 0) su::Observe("scan-failures-entry-0");
                                            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
                                            const auto detail = HarkenSearch::DescribeScanFailure(entry.message);
                                            // Observed lines let the isolation QA read the text it checks, instead of
                                            // judging a screenshot.
                                            const auto clipMin = ImGui::GetWindowDrawList()->GetClipRectMin();
                                            const auto clipMax = ImGui::GetWindowDrawList()->GetClipRectMax();
                                            const ImVec4 clip(clipMin.x, clipMin.y, clipMax.x, clipMax.y);
                                            const auto drawDetailLine = [&clip](const char* id, const std::string& text) {
                                                const auto pos = ImGui::GetCursorScreenPos();
                                                ImGui::TextWrapped("%s", text.c_str());
                                                su::ObserveText(id, text.c_str(), pos, clip, ImGui::GetFont(), ImGui::GetFontSize());
                                            };
                                            if (HarkenSearch::ScanFailureHasExplanation(detail)) {
                                                drawDetailLine("scan-failures-detail-reason", detail.reason);
                                                if (!detail.advice.empty())
                                                    drawDetailLine("scan-failures-detail-advice", detail.advice);
                                                if (!detail.condition.empty())
                                                    drawDetailLine("scan-failures-detail-condition",
                                                        HarkenSearch::ScanFailureConditionLine(detail));
                                                if (!detail.path.empty())
                                                    drawDetailLine("scan-failures-detail-path",
                                                        std::string(L(Main_PathLabelSpace)) + detail.path);
                                            } else {
                                                drawDetailLine("scan-failures-detail-raw", detail.raw);
                                            }
                                            ImGui::PopTextWrapPos();
                                            ImGui::TreePop();
                                        } else if (i == 0) su::Observe("scan-failures-entry-0");
                                        ImGui::PopID();
                                    }
                                    int listed = 0;
                                    for (const auto& entry : report.entries) listed += entry.count;
                                    if (report.failed > listed) ImGui::TextWrapped(L(Main_MoreErrorsOmittedFmt), report.failed - listed);
                                }
                                ImGui::EndChild();
                            }
                        }
                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();
                        if (aura::ui::ActionButton(L(Set_ScanFailureHistoryRefresh), ImVec2(120, actionH), aura::ui::ButtonVariant::Quiet)) {
                            refreshScanFailureReports();
                        }
                        su::Observe("scan-failures-refresh");
                        ImGui::SameLine(0.0f, 8.0f);
                        // Export only what is on screen: one report, one CSV.
                        const bool canExport = !s_scanFailureReport.id.empty();
                        if (!canExport) ImGui::BeginDisabled();
                        if (aura::ui::ActionButton(L(Set_ScanFailureExport), ImVec2(120, actionH), aura::ui::ButtonVariant::Quiet)) {
                            const auto stamp = HarkenSearch::FormatScanFailureReportTime(s_scanFailureReport.finishedAtMs);
                            std::string suggested = "scan-failures";
                            for (const char unit : stamp) suggested += (unit == ':' || unit == ' ') ? '-' : unit;
                            suggested += ".csv";
                            const std::string target = Platform::ScanFailureDialogs::SaveScanFailureCsvFileDialogUtf8(
                                g_hwnd, suggested);
                            if (!target.empty()) {
                                std::string error;
                                s_scanFailureExportOk = HarkenSearch::ExportScanFailureReportCsv(
                                    s_scanFailureReport, target, &error);
                                s_scanFailureExportDetail = s_scanFailureExportOk ? target : error;
                            }
                        }
                        if (!canExport) ImGui::EndDisabled();
                        su::Observe("scan-failures-export");
                        if (HoveredForHelp()) {
                            aura::ui::Tooltip(L(Set_ScanFailureExportHint));
                        }
                        ImGui::SameLine(0.0f, 8.0f);
                        if (aura::ui::ActionButton(L(Close), ImVec2(100, actionH), aura::ui::ButtonVariant::PrimarySearch)) {
                            ImGui::CloseCurrentPopup();
                        }
                        su::Observe("scan-failures-close");
                        // One line of feedback: where it went, or why it did not.
                        if (!s_scanFailureExportDetail.empty()) {
                            const ImVec4 ink = s_scanFailureExportOk ? ImGui::GetStyleColorVec4(ImGuiCol_Text)
                                                                     : ImVec4(0.90f, 0.45f, 0.35f, 1.0f);
                            ImGui::PushStyleColor(ImGuiCol_Text, ink);
                            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
                            ImGui::TextWrapped(s_scanFailureExportOk ? L(Set_ScanFailureExportedFmt)
                                                                     : L(Set_ScanFailureExportFailed),
                                               s_scanFailureExportDetail.c_str());
                            su::ObserveText(s_scanFailureExportOk ? "scan-failures-export-ok" : "scan-failures-export-failed",
                                            s_scanFailureExportDetail.c_str(), ImGui::GetItemRectMin(),
                                            ImVec4(ImGui::GetWindowDrawList()->GetClipRectMin().x,
                                                   ImGui::GetWindowDrawList()->GetClipRectMin().y,
                                                   ImGui::GetWindowDrawList()->GetClipRectMax().x,
                                                   ImGui::GetWindowDrawList()->GetClipRectMax().y),
                                            ImGui::GetFont(), ImGui::GetFontSize());
                            ImGui::PopTextWrapPos();
                            ImGui::PopStyleColor();
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::PopStyleVar();
#ifndef __APPLE__
                    drawWaveCache();
#endif

                    ImGui::Spacing();
                    ImGui::Separator();
#ifdef __APPLE__
                    ImGui::TextUnformatted(L(Relink_Title));
#else
                    ImGui::TextDisabled("%s", L(Relink_Title));
#endif
                    if (state.openRelinkMaintenanceSettings) {
                        ImGui::SetScrollHereY(0.0f);
                        state.openRelinkMaintenanceSettings = false;
                    }
                    if (aura::ui::ActionButton(relinkLabel, ImVec2(actionW, actionH))) {
                        state.showRelinkDialog = true;
                        state.panelRelink.visible = true;
                    }
                    }
