        using DiagnosticInput = HarkenSearch::DiagnosticBundleInputStatus;
        using DiagnosticArchive = HarkenSearch::DiagnosticLogBundleStatus;
        using DiagnosticResult = HarkenSearch::DiagnosticSupportBundleResult;
        static auto& diagnosticLogger = DiagnosticsLogger::instance();
        static struct {
            std::future<DiagnosticResult> pending;
            std::optional<DiagnosticResult> result;
            std::filesystem::path directory;
            bool scrollToResult = false;
        } diagnosticExport;

        if (diagnosticExport.pending.valid() &&
            diagnosticExport.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                diagnosticExport.result = diagnosticExport.pending.get();
            } catch (...) {
                diagnosticExport.result.emplace();
            }
            diagnosticExport.scrollToResult = true;
        }

        auto drawDiagnosticExportButton = [&] {
            ImGui::BeginDisabled(diagnosticExport.pending.valid());
            if (aura::ui::ActionButton(L(SetUX_DiagnosticExportButton))) {
                diagnosticExport.result.reset();
                diagnosticExport.directory.clear();
                try {
                    auto directory = std::filesystem::u8path(Platform::GetAppDataDir());
                    if (directory.is_absolute()) {
                        diagnosticExport.directory = directory / "diagnostic-exports";
                        const auto clickMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
                        diagnosticExport.pending = std::async(std::launch::async,
                            [clickMs, directory = diagnosticExport.directory] {
                                DiagLogSnapshot snapshot;
                                snapshot.clickMs = clickMs;
                                const DiagLogSnapshot* captured = &snapshot;
                                if (diagnosticLogger.isEnabled()) {
                                    captured = nullptr;
                                    for (int attempt = 0; attempt < 4; ++attempt) {
                                        if (diagnosticLogger.trySnapshotForExport(clickMs, snapshot)) {
                                            captured = &snapshot;
                                            break;
                                        }
                                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                    }
                                }
                                const auto update = Platform::UpdatePersistence::ReadPersistedUpdateStateForDiagnostics();
                                return HarkenSearch::WriteDiagnosticSupportBundle(clickMs, captured, update, directory);
                            });
                    } else {
                        diagnosticExport.result.emplace();
                    }
                } catch (...) {
                    diagnosticExport.result.emplace();
                }
            }
            ImGui::EndDisabled();
        };

        auto drawDiagnosticExportStatus = [&](float wrapX) {
            const auto drawStatus = [&](const char* status) {
                ImGui::PushTextWrapPos(wrapX);
                ImGui::TextUnformatted(status);
                ImGui::PopTextWrapPos();
                su::Observe("diagnostic-export-status");
                auto* draw = ImGui::GetWindowDrawList();
                const auto min = draw->GetClipRectMin(), max = draw->GetClipRectMax();
                su::ObserveText("diagnostic-export-message", status, ImGui::GetItemRectMin(),
                    ImVec4(min.x,min.y,max.x,max.y), ImGui::GetFont(), ImGui::GetFontSize());
            };
            if (diagnosticExport.pending.valid()) {
                drawStatus(L(SetUX_DiagnosticExportBusy));
                return;
            }
            if (!diagnosticExport.result) return;
            const auto& result = *diagnosticExport.result;
            const bool saved = result.archive.status == DiagnosticArchive::Written;
            const bool partial = saved &&
                (result.diagnostics != DiagnosticInput::Included || result.updateState != DiagnosticInput::Included);
            std::string status = saved ? L(SetUX_DiagnosticExportSaved) :
                result.archive.status == DiagnosticArchive::PermissionDenied
                    ? L(SetUX_DiagnosticExportNoPermission) : L(SetUX_DiagnosticExportFailed);
            const auto addMissing = [&](const char* detail) {
                status += L(SetUX_DiagnosticExportSeparator);
                status += detail;
            };
            if (saved) {
                if (result.diagnostics == DiagnosticInput::Disabled) addMissing(L(SetUX_DiagnosticExportLogOff));
                else if (result.diagnostics == DiagnosticInput::Missing) addMissing(L(SetUX_DiagnosticExportLogMissing));
                else if (result.diagnostics != DiagnosticInput::Included) addMissing(L(SetUX_DiagnosticExportLogUnreadable));
                if (result.updateState == DiagnosticInput::Missing) addMissing(L(SetUX_DiagnosticExportStateMissing));
                else if (result.updateState != DiagnosticInput::Included) addMissing(L(SetUX_DiagnosticExportStateUnreadable));
            }
            ImGui::TextColored(!saved ? preview.volumeClipColor : partial ? preview.meterWarning : preview.volumeColor,
                               "%s", !saved ? ICON_LC_X : partial ? "!" : ICON_LC_CHECK);
            ImGui::SameLine();
            drawStatus(status.c_str());
            if (saved) {
                const auto* link = L(SetUX_DiagnosticExportReveal);
                const float gap = 16.f;
                if (ImGui::GetItemRectMax().x + gap + ImGui::CalcTextSize(link).x <=
                    ImGui::GetWindowPos().x - ImGui::GetScrollX() + wrapX)
                    ImGui::SameLine(0, gap);
                ImGui::PushStyleColor(ImGuiCol_TextLink, preview.controlAccent);
                const bool reveal = ImGui::TextLink(link);
                ImGui::PopStyleColor();
                su::Observe("diagnostic-export-reveal");
                if (reveal) RevealFileInExplorer(result.archive.path.u8string());
            }

            const auto& location = saved ? result.archive.path : diagnosticExport.directory;
            if (location.empty()) {
                diagnosticExport.scrollToResult = false;
                return;
            }
            const std::string fullPath = location.u8string();
            const float available = std::max(0.f, wrapX - ImGui::GetCursorPosX());
            std::string visible = fullPath;
            if (ImGui::CalcTextSize(fullPath.c_str()).x > available) {
                std::vector<size_t> boundaries{0};
                for (size_t offset = 1; offset < fullPath.size(); ++offset) {
                    if ((static_cast<unsigned char>(fullPath[offset]) & 0xc0) != 0x80)
                        boundaries.push_back(offset);
                }
                boundaries.push_back(fullPath.size());
                size_t low = 0, high = boundaries.size() - 2;
                visible = u8"…";
                while (low <= high) {
                    const size_t keep = low + (high - low) / 2;
                    const auto prefix = boundaries[keep / 3];
                    const auto suffix = boundaries[boundaries.size() - 1 - (keep - keep / 3)];
                    auto candidate = fullPath.substr(0, prefix) + u8"…" + fullPath.substr(suffix);
                    if (ImGui::CalcTextSize(candidate.c_str()).x <= available) {
                        visible = std::move(candidate);
                        low = keep + 1;
                    } else if (keep > 0) {
                        high = keep - 1;
                    } else {
                        break;
                    }
                }
            }
            ImGui::TextColored(ImLerp(preview.dialogBG, ImGui::GetStyleColorVec4(ImGuiCol_Text), .76f),
                               "%s", visible.c_str());
            su::Observe("diagnostic-export-path");
            if (diagnosticExport.scrollToResult) {
                diagnosticExport.scrollToResult = false;
                if (ImGui::GetItemRectMax().y > ImGui::GetWindowDrawList()->GetClipRectMax().y)
                    ImGui::SetScrollHereY(1.f);
            }
            if (visible != fullPath && ImGui::BeginItemTooltip()) {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.f);
                ImGui::TextUnformatted(fullPath.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        };
