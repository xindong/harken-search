// Existing native specialty UI, hosted by the settings action dialog.
                    ImGui::Text("%s", L(Main_HealthCenterTitle));
                    ImGui::Separator();
                    static RepairCenterSnapshot s_repairSnapshot;
                    static bool s_repairSnapshotReady = false;
                    if (aura::ui::SettingsButtonRow(
                            L(Main_RefreshHealthBtn),
                            ImVec2(180, 28),
                            aura::ui::SettingsRowOptions{
                                L(Main_RefreshHealthHint) })) {
                        s_repairSnapshot = state.database.getRepairCenterSnapshot();
                        s_repairSnapshotReady = true;
                    }                    if (s_repairSnapshotReady) {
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
                    ImGui::Spacing();

                    ImGui::TextUnformatted(L(Set_SimilarAnalysisMaintenance));
                    ImGui::Separator();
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
                    if (aura::ui::ActionButton(L(Set_ClearSimilarAnalysis), ImVec2(240, 28),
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
                        if (aura::ui::ActionButton(L(Set_ConfirmClearSimilar), ImVec2(180, 28),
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
                        if (aura::ui::ActionButton(L(Set_CancelClearSimilar), ImVec2(100, 28),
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
                    ImGui::Spacing();

                    ImGui::BeginDisabled(state.cleanupInvalidRecordsActive);
                    if (aura::ui::ActionButton(L(Set_CleanInvalid2), ImVec2(180, 28))) {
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
                    ImGui::EndDisabled();
                    if (state.cleanupInvalidRecordsActive) {
                        const int prog = state.cleanupInvalidRecordsProgress.load(std::memory_order_relaxed);
                        const int tot = state.cleanupInvalidRecordsTotal.load(std::memory_order_relaxed);
                        float frac = (tot > 0) ? (float)prog / (float)tot : 0.0f;
                        char buf[128];
                        snprintf(buf, sizeof(buf), u8"%d / %d", prog, tot);
                        DrawUnifiedProgressBar(frac, ImVec2(-1, 0), buf);
                        if (aura::ui::SmallActionButton(L(Set_CancelClean), aura::ui::ButtonVariant::Quiet)) state.cleanupInvalidRecordsCancel = true;
                    }
                    // 重建封面索引始终新起一行，避免清理进行时 SameLine 随「取消清理」导致位置跑偏
                    ImGui::BeginDisabled(state.coverRebuildActive);
                    if (aura::ui::ActionButton(L(Set_RebuildCoverIndex), ImVec2(180, 28))) {
                        state.audioEngine.stop();
                        ForceCoverWallReload(state);
                        StartCoverRebuild(state);
                    }
                    ImGui::EndDisabled();
                    if (state.coverRebuildActive) {
                        float progress = state.coverRebuildTotal > 0
                            ? (float)state.coverRebuildProgress / (float)state.coverRebuildTotal : 0.0f;
                        char buf[128];
                        snprintf(buf, sizeof(buf), L(Scan_ProgressCountFmt),
                                 (long long)state.coverRebuildProgress, (long long)state.coverRebuildTotal, state.coverRebuildFound);
                        DrawUnifiedProgressBar(progress, ImVec2(-1, 0), buf);
                        if (aura::ui::SmallActionButton(L(Set_CancelRebuild), aura::ui::ButtonVariant::Quiet)) state.coverRebuildCancel = true;
                    }

                    // 扫描失败记录：结果弹窗关掉后，失败明细仍能从本机查回。文件按
                    // 产出时间留 30 天，只删报告，不动音频和库数据。
                    ImGui::Spacing();
                    ImGui::Text("%s", L(Set_ScanFailureHistory));
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", L(Set_ScanFailureHistoryRetention));
                    ImGui::Separator();
                    static std::vector<HarkenSearch::ScanFailureReportSummary> s_scanFailureReports;
                    static HarkenSearch::ScanFailureReport s_scanFailureReport;
                    static int s_scanFailureSelected = -1;
                    static std::string s_scanFailureError;
                    auto scanFailureStore = HarkenSearch::ScanFailureHistoryStore(
                        HarkenSearch::DefaultScanFailureHistoryDirectory(Platform::GetAppDataDir()));
                    const auto refreshScanFailureReports = [&scanFailureStore] {
                        scanFailureStore.PruneExpired(HarkenSearch::NowUnixMilliseconds());
                        s_scanFailureReports.clear();
                        s_scanFailureReport = {};
                        s_scanFailureSelected = -1;
                        s_scanFailureError.clear();
                        if (!scanFailureStore.List(s_scanFailureReports)) s_scanFailureError = scanFailureStore.Error();
                    };
                    if (aura::ui::ActionButton(L(Set_ScanFailureHistoryOpen), ImVec2(180, 28))) {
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
                    PlaceScanDialogInMainViewport("###ScanFailureHistory", historyWidth,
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
                        } else if (BeginTransientScrollbarChild("##ScanFailureReportList", ImVec2(0, 136))) {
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
                                            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
                                            ImGui::TextWrapped("%s", entry.message.c_str());
                                            ImGui::PopTextWrapPos();
                                            ImGui::TreePop();
                                        }
                                        ImGui::PopID();
                                    }
                                    int listed = 0;
                                    for (const auto& entry : report.entries) listed += entry.count;
                                    if (report.failed > listed) ImGui::TextWrapped(L(Main_MoreErrorsOmittedFmt), report.failed - listed);
                                    ImGui::EndChild();
                                }
                            }
                        }
                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();
                        if (aura::ui::ActionButton(L(Set_ScanFailureHistoryRefresh), ImVec2(120, 32), aura::ui::ButtonVariant::Quiet)) {
                            refreshScanFailureReports();
                        }
                        su::Observe("scan-failures-refresh");
                        ImGui::SameLine(0.0f, 8.0f);
                        if (aura::ui::ActionButton(L(Close), ImVec2(100, 32), aura::ui::ButtonVariant::PrimarySearch)) {
                            ImGui::CloseCurrentPopup();
                        }
                        su::Observe("scan-failures-close");
                        ImGui::EndPopup();
                    }
                    ImGui::PopStyleVar();


                    ImGui::Spacing();
                    ImGui::Text("%s", L(Set_WaveCache));
                    ImGui::Separator();
                    static int s_detailPurged = -1, s_miniPurged = -1;
                    if (aura::ui::ActionButton(L(Set_ClearDetailCache), ImVec2(180, 28), aura::ui::ButtonVariant::Danger)) {
                        s_detailPurged = state.database.purgeAllWaveformDetail();
                        DIAG_ACTION_FMT("Database", "ManualPurgeWaveformDetail: rows=%d", s_detailPurged);
                    }
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearDetailHint));
                    if (s_detailPurged >= 0) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.3f,0.8f,0.3f,1), L(Set_ClearedN), s_detailPurged);
                    }
                    if (aura::ui::ActionButton(L(Set_ClearMiniCache), ImVec2(180, 28), aura::ui::ButtonVariant::Danger)) {
                        s_miniPurged = state.database.purgeAllMiniWaveform();
                        DIAG_ACTION_FMT("Database", "ManualPurgeMiniWaveform: rows=%d", s_miniPurged);
                    }
                    if (HoveredForHelp()) aura::ui::Tooltip(L(Set_ClearMiniHint));
                    if (s_miniPurged >= 0) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.3f,0.8f,0.3f,1), L(Set_ClearedN), s_miniPurged);
                    }


if (aura::ui::RenderRelinkTool(state)) RefreshSearchResults(state, true);
