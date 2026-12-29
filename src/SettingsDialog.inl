// Included inside DrawDialogs so the existing native specialty operations keep
// their original owners. Draft state and the searchable catalog are separate.
{
    namespace su = harken::settings;
    namespace schedule = harken::theme_schedule;
    // Actual main-interface rendering used the draft; editing and Apply must
    // compare against committed preferences, never the temporary render values.
    const bool resumeAppearancePreview=su::AppearancePreview().Active();
    su::EndAppearancePreview(state);
    auto& editor=su::SettingsEditor();
    auto& draft=editor.app.Value();
    auto& runtime=editor.runtime.Value();
#include "SettingsAvatarPreview.inl"
    auto setReverseForVisibility=[&](bool reversed) {
        if (state.audioEngine.isReversed()==reversed) return true;
        const float in=state.audioEngine.getInPoint(), out=state.audioEngine.getOutPoint();
        if (!state.audioEngine.setReverse(reversed)) return false;
        if ((in>0.0f || out<1.0f) && in<out) {
            state.audioEngine.clearInOutPoints();
            state.audioEngine.setInPoint(1.0f-out);
            state.audioEngine.setOutPoint(1.0f-in);
        }
        return true;
    };
    auto applyEffectVisibility=[&](const TransportEffectVisibility& before,
                                   const TransportEffectVisibility& after) {
        // Reverse must be bypassed before a mono change reloads the file and
        // clears its engine flag. Capture its requested state before either.
        if (before.reverse && !after.reverse) {
            state.hiddenReverseRestore=state.audioEngine.isReversed() || state.pendingReverseRestore;
            state.pendingReverseRestore=false;
            if (state.audioEngine.isReversed() && !setReverseForVisibility(false)) {
                state.loadErrorToast=L(Player_ReverseFailed);
                state.loadErrorToastUntil=ImGui::GetTime()+4.0;
            }
        }
        state.audioEngine.setTransportEffectVisibility(after);
        if (before.mono && !after.mono) {
            state.hiddenMonoRestore=state.audioEngine.isMono();
            state.audioEngine.setMono(false);
        } else if (!before.mono && after.mono) {
            state.audioEngine.setMono(state.hiddenMonoRestore);
        }
        if (!before.reverse && after.reverse && state.hiddenReverseRestore) {
            if (!state.audioEngine.isLoaded()) state.pendingReverseRestore=true;
            else if (!setReverseForVisibility(true)) state.pendingReverseRestore=true;
        }
    };
    auto refreshCommittedTheme=[&](AppTheme previousTheme) {
        ThemeColors::deactivateCustomTheme();
        if (state.settings.theme==AppTheme::Custom && !state.settings.customThemeName.empty()) {
            std::string customThemePath = GetExeDirUtf8()+"\\theme_custom.json";
            if (!g_appSettingsPathUtf8.empty()) {
                const std::filesystem::path customPath =
                    harken::theme_library::CustomThemePath(std::filesystem::u8path(g_appSettingsPathUtf8));
                if (!customPath.empty()) {
                    std::string adoptError;
                    harken::theme_library::AdoptLegacyCustomTheme(
                        std::filesystem::u8path(GetExeDirUtf8()+"\\theme_custom.json"), customPath, adoptError);
                    customThemePath = customPath.u8string();
                }
            }
            ThemeColors::loadAndApplyThemeFile(customThemePath,nullptr,false,"SettingsApply",(int)previousTheme,ThemeDiagName(previousTheme),false);
        }
        ThemeColors::markPendingUiChromeResync();
    };
    auto apply=[&]() -> bool {
        editor.error.clear();
        if (!editor.ChangedCount()) return true;
        const auto oldSettings=su::CaptureSettings(state);
        const auto oldRuntime=su::CaptureRuntime(state);
        const float oldEngineVolume=state.audioEngine.getVolume();
        const bool oldHiddenMonoRestore=state.hiddenMonoRestore;
        const bool oldHiddenReverseRestore=state.hiddenReverseRestore;
        const bool oldPendingReverseRestore=state.pendingReverseRestore;
        auto next=editor.app.MergeInto(oldSettings,editor.resetAll);
        next.dawTargets=oldSettings.dawTargets;
        if (!editor.dawTargets.MergeInto(next.dawTargets)) {
            editor.error=L(DawPrefs_TooManyTargets);
            return false;
        }
        next.reaperSetupNoticeDismissed=oldSettings.reaperSetupNoticeDismissed;
        next.pluginValues=oldSettings.pluginValues;
        for (const auto& [key,value]:editor.pluginEdits) next.pluginValues[key]=value;
        next.rowHeight=next.getEffectiveRowHeight();
        const auto nextRuntime=editor.runtime.MergeInto(oldRuntime,editor.resetAll);
        // Device identity is checked again at Apply, since a USB device can
        // disappear or reorder while the settings dialog is open.
        const auto previousDeviceId=state.audioEngine.getCurrentOutputDeviceId();
        const int previousDeviceIndex=state.audioEngine.getCurrentOutputDeviceIndex();
        const auto previousDeviceName=state.audioEngine.getCurrentOutputDeviceName();
        auto restoreOutput=[&]() {
            const int index=ResolveOutputDeviceIdentity(editor.devices,previousDeviceIndex,previousDeviceName,previousDeviceId);
            const bool ok=index>=-1 && state.audioEngine.switchOutputDevice(index) && state.audioEngine.getCurrentOutputDeviceIndex()==index;
            state.settings.audioOutputDeviceIndex=state.audioEngine.getCurrentOutputDeviceIndex();
            state.settings.audioOutputDeviceName=state.settings.audioOutputDeviceIndex<0?std::string{}:state.audioEngine.getCurrentOutputDeviceName();
            return ok;
        };
        const bool deviceChanged=editor.deviceEdited || next.audioOutputDeviceIndex!=oldSettings.audioOutputDeviceIndex || next.audioOutputDeviceName!=oldSettings.audioOutputDeviceName;
        if (deviceChanged) {
            editor.devices=state.audioEngine.enumerateOutputDevices();
            const int resolved=ResolveOutputDeviceIdentity(editor.devices,next.audioOutputDeviceIndex,next.audioOutputDeviceName,editor.deviceIdentity);
            if (resolved<-1) { editor.error=L(SetUX_OutputDevicesChangedChooseADeviceAgain); return false; }
            next.audioOutputDeviceIndex=resolved;
            next.audioOutputDeviceName=resolved<0?std::string{}:editor.devices[resolved].name;
            if (!state.audioEngine.switchOutputDevice(resolved) || state.audioEngine.getCurrentOutputDeviceIndex()!=resolved) {
                editor.error=restoreOutput()?L(SetUX_CouldNotSwitchOutputDeviceYourChangesAreKept):L(SetUX_OutputRestoreFailed);
                return false;
            }
        }
        const auto previousDay=schedule::Palette(schedule::Period::Day);
        const auto previousNight=schedule::Palette(schedule::Period::Night);
        const auto previousDayName=schedule::ImportedThemeName(schedule::Period::Day);
        const auto previousNightName=schedule::ImportedThemeName(schedule::Period::Night);
        bool dayWritten=false,nightWritten=false;
        std::string paletteError;
        bool saved=true;
        auto savePaletteIfChanged=[&](schedule::Period period,int nextIndex,int oldIndex,
                                     const std::string& nextImported,const std::string& oldImported,bool& written) {
            if (nextIndex==oldIndex && nextImported==oldImported) return true;
            ThemeColorScheme scheme;
            if (!su::ResolveSchedulePalette(nextIndex,nextImported,scheme)) return false;
            written=schedule::SavePalette(period,scheme,paletteError,nextImported);
            return written;
        };
        saved=savePaletteIfChanged(schedule::Period::Day,nextRuntime.day,oldRuntime.day,
            nextRuntime.dayImported,oldRuntime.dayImported,dayWritten);
        if (saved) saved=savePaletteIfChanged(schedule::Period::Night,nextRuntime.night,oldRuntime.night,
            nextRuntime.nightImported,oldRuntime.nightImported,nightWritten);
        const auto nextMode=next.themeScheduleMode;
        const auto liveTheme=state.settings.theme;
        const bool liveUseCustomColors=state.settings.useCustomColors;
        const bool themePreferencesChanged=nextMode!=oldSettings.themeScheduleMode ||
            next.theme!=oldSettings.theme || next.useCustomColors!=oldSettings.useCustomColors;
        if (themePreferencesChanged) schedule::SetMode(state,schedule::Mode::Off);
        if (themePreferencesChanged) next.themeScheduleMode=schedule::Mode::Off;
        else {
            next.theme=state.settings.theme;
            next.useCustomColors=state.settings.useCustomColors;
        }
        state.settings=next;
        state.settings.syncFromListeningMode();
        su::WriteRuntime(state,nextRuntime);
        schedule::SetMode(state,nextMode);
        const bool volumeApplied=saved && !next.loudnessNormEnabled &&
            (editor.resetAll || next.defaultVolume!=oldSettings.defaultVolume || next.loudnessNormEnabled!=oldSettings.loudnessNormEnabled);
        if(volumeApplied)state.audioEngine.setVolume(next.defaultVolume);
        const auto& oldVisibility=oldSettings.transportEffectVisibility;
        const auto& newVisibility=next.transportEffectVisibility;
        const bool visibilityChanged=oldVisibility!=newVisibility;
        std::optional<bool> monoModeForSave;
        if (saved && visibilityChanged) {
            // Save the requested state first. A failed disk write must leave
            // playback untouched, especially for effects that reload audio.
            if (oldVisibility.mono && !newVisibility.mono)
                state.hiddenMonoRestore=state.audioEngine.isMono();
            else if (!oldVisibility.mono && newVisibility.mono)
                monoModeForSave=state.hiddenMonoRestore;
            if (oldVisibility.reverse && !newVisibility.reverse)
                state.hiddenReverseRestore=state.audioEngine.isReversed() || state.pendingReverseRestore;
        }
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
        if (su::failSaveOnce) { su::failSaveOnce=false; saved=false; }
#endif
        if (saved) saved=TrySaveAppSettings(state,monoModeForSave);
        if (!saved) {
            state.hiddenMonoRestore=oldHiddenMonoRestore;
            state.hiddenReverseRestore=oldHiddenReverseRestore;
            state.pendingReverseRestore=oldPendingReverseRestore;
            std::string rollbackError;
            bool restored=true;
            if (dayWritten) restored &= schedule::SavePalette(schedule::Period::Day,previousDay,rollbackError,previousDayName);
            if (nightWritten) restored &= schedule::SavePalette(schedule::Period::Night,previousNight,rollbackError,previousNightName);
            if (themePreferencesChanged) schedule::SetMode(state,schedule::Mode::Off);
            state.settings=oldSettings;
            if (themePreferencesChanged) {
                state.settings.themeScheduleMode=schedule::Mode::Off;
                schedule::SetMode(state,oldSettings.themeScheduleMode);
            } else {
                state.settings.theme=liveTheme;
                state.settings.useCustomColors=liveUseCustomColors;
            }
            su::WriteRuntime(state,oldRuntime);
            const bool outputRestored=!deviceChanged || restoreOutput();
            if(volumeApplied)state.audioEngine.setVolume(oldEngineVolume);
            editor.error=restored ? L(SetUX_SaveFailedChangesAreKeptCheckTheSettingsFolderAndRetry)
                : L(SetUX_SaveFailedAndSomePaletteFilesCouldNotBeRestoredCheckTheSettingsFolder);
            if (!outputRestored) editor.error += std::string(" ")+L(SetUX_OutputRestoreFailed);
            return false;
        }
#ifdef __APPLE__
        if (oldSettings.preventDiskIdleWhileOpen != state.settings.preventDiskIdleWhileOpen) {
            Platform::SetDiskIdlePrevention(state.settings.preventDiskIdleWhileOpen);
        }
#endif
        if (visibilityChanged) applyEffectVisibility(oldVisibility,newVisibility);
        g_currentLanguage=state.settings.language;
        g_miniWaveformRmsBodyStyle=state.settings.miniWaveformRmsBodyStyle;
        g_hideWindowOnDrag=state.settings.hideWindowOnDrag;
        g_hideWindowOnDragDelayMs=static_cast<UINT>(state.settings.hideWindowOnDragDelayMs);
        state.audioEngine.setFadeInOutEnabled(state.settings.fadeInOutEnabled);
        state.audioEngine.setFadeInOutMs(state.settings.fadeInOutMs);
        state.database.setSettings(&state.settings);
        if (oldSettings.folderTreePathMode!=state.settings.folderTreePathMode) StartDeferredSidebarBootstrap(state,true,false);
        if (oldSettings.enableShowManagerHotkey!=state.settings.enableShowManagerHotkey ||
            oldSettings.showManagerHotkey.toString()!=state.settings.showManagerHotkey.toString()) ApplyShowManagerGlobalHotkey(state.settings);
        if (oldSettings.idleAssetBackfillEnabled!=state.settings.idleAssetBackfillEnabled || oldSettings.idleAssetBackfillDelayMinutes!=state.settings.idleAssetBackfillDelayMinutes) {
            state.lastInputTime=std::chrono::steady_clock::now(); ScheduleNextIdleAssetBackfillCheck(state,state.lastInputTime);
        }
        if (nextRuntime.spectrum && (oldRuntime.fft!=nextRuntime.fft || !oldRuntime.spectrum)) state.spectrogramNeedsUpdate=true;
        const bool restoreManualTheme=oldSettings.themeScheduleMode!=schedule::Mode::Off &&
            state.settings.themeScheduleMode==schedule::Mode::Off && state.settings.theme==AppTheme::Custom;
        if (themePreferencesChanged && (oldSettings.theme!=state.settings.theme ||
            oldSettings.useCustomColors!=state.settings.useCustomColors || restoreManualTheme)) {
            refreshCommittedTheme(oldSettings.theme);
        }
        DevTools_SetEnabled(state.settings.diagnosticMode); SetDiagnosticFileEnabled(state.settings.diagnosticMode);
        editor.Reset(state);
        return true;
    };
    auto requestClose=[&]() {
        if (editor.ChangedCount()) { editor.closePrompt=true; editor.closeAfterPrompt=true; }
        else { editor.open=false; ImGui::CloseCurrentPopup(); }
    };
    auto requestAction=[&](const char* action) {
        editor.action=action;
        if (editor.ChangedCount()) {editor.closePrompt=true;editor.closeAfterPrompt=false;}
    };
    if (state.showSettingsDialog) {
        editor.Reset(state); editor.open=true; editor.closePrompt=false; editor.action.clear();
        editor.themeImportResult.clear();
#if defined(_WIN32) || defined(__APPLE__)
        editor.reaperConfigOpen=false;
        editor.reaperDiagnosticsOpen=false;
        editor.reaperFocusPath=false;
        editor.reaperDetectedPath.clear();
        editor.reaperConsentDestination.clear();
#endif
        editor.page=state.openDawIntegrationSettings ? su::Page::DawIntegration : su::Page::Appearance;
        const int requestedPage = su::QaRequestedSettingsPage().exchange(-1);
        if (requestedPage >= 0) editor.page = static_cast<su::Page>(requestedPage);
        if (state.openRelinkMaintenanceSettings) {
            editor.page=su::Page::Library;
            requestAction("maintenance");
        }
        if (state.openDawIntegrationSettings || state.openRelinkMaintenanceSettings) {
            editor.highlightId.clear();
            editor.scrollToTop=true;
        }
        state.openDawIntegrationSettings=false;
        editor.query[0]=0;
        if (requestedPage >= 0)
            editor.focusId = requestedPage == static_cast<int>(su::Page::Interaction) ? "hotkey" : "themeEditor";
        else editor.focusId.clear();
        editor.plugin=std::exchange(state.openPluginSettings,{});
        if (!editor.plugin.empty()) {editor.page=su::Page::Plugins;editor.focusId="plugin."+editor.plugin;}
        editor.devices=state.audioEngine.enumerateOutputDevices();
        ImGui::OpenPopup("###HarkenSettings"); state.showSettingsDialog=false;
    }
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
    su::observation={}; su::observation.frame=ImGui::GetFrameCount();
#endif
    const auto* viewport=ImGui::GetMainViewport();
    const float maxW=std::max(640.f,viewport->WorkSize.x-40.f), maxH=std::max(480.f,viewport->WorkSize.y-40.f);
    float savedW=state.settings.settingsDialogWidth, savedH=state.settings.settingsDialogHeight;
#ifdef __APPLE__
    const ImVec2 minimum(std::min(AppSettings::kMacSettingsDialogMinWidth,maxW),std::min(520.f,maxH));
#else
    const ImVec2 minimum(std::min(880.f,maxW),std::min(600.f,maxH));
    if (savedW<=860 && savedH<=560) {savedW=1120;savedH=800;}
#endif
    ImGui::SetNextWindowSize(ImVec2(std::clamp(savedW,minimum.x,maxW),std::clamp(savedH,minimum.y,maxH)),ImGuiCond_Appearing);
    // A window made smaller while Settings is open would leave the dialog hanging over its edge.
    const bool shrunk=viewport->WorkSize.x<editor.workSize.x || viewport->WorkSize.y<editor.workSize.y;
    editor.workSize=viewport->WorkSize;
    ImGui::SetNextWindowPos(viewport->GetCenter(),shrunk?ImGuiCond_Always:ImGuiCond_Appearing,ImVec2(.5f,.5f));
    ImGui::SetNextWindowSizeConstraints(minimum,ImVec2(maxW,maxH));
    // The main interface previews the same draft before this dialog is drawn.
    // Committed preferences remain unchanged until Apply succeeds.
    const auto preview=(draft.theme!=AppTheme::Custom) ? MakeBuiltinScheme(draft.theme) : ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_PopupBg,preview.dialogBG);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,preview.dialogBG);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,preview.dialogBG);
    ImGui::PushStyleColor(ImGuiCol_Text,preview.interfaceText);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled,preview.metadataPanelText);
    ImGui::PushStyleColor(ImGuiCol_Border,preview.chromeBorder);
    ImGui::PushStyleColor(ImGuiCol_FrameBg,preview.frameBgBase);
    ImGui::PushStyleColor(ImGuiCol_CheckMark,preview.controlAccent);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab,preview.controlAccent);
    ImGui::PushStyleColor(ImGuiCol_Header,ThemeColors::popupSelectionBG(preview));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(0,0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2(12,8));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,6.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,1.f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(12,10));
    if (ImGui::BeginPopupModal("###HarkenSettings",nullptr,ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse)) {
        if (const int requested = su::QaRequestedSettingsPage().exchange(-1); requested >= 0) {
            editor.page = static_cast<su::Page>(requested);
            editor.focusId = requested == static_cast<int>(su::Page::Interaction) ? "hotkey" : "themeEditor";
            editor.scrollToTop = false;
        }
        {
        ReadingTextScope reading;
        // Preview the selected reading size throughout Settings, including sizes below 18 px.
        const float settingsBodyPx=static_cast<float>(ClampSettingsFontSize(draft.readingFontSize));
        const float settingsTitlePx=settingsBodyPx*(4.f/3.f);
        ImGui::PushFont(GetUIFontRegular(),settingsBodyPx);
        const auto winPos=ImGui::GetWindowPos(),winSize=ImGui::GetWindowSize();
#ifdef HARKEN_UI_CLIP_CHECK
        ui_clip::Dialog(static_cast<int>(editor.page));
#endif
        state.settings.settingsDialogWidth=winSize.x; state.settings.settingsDialogHeight=winSize.y;
        float navTextW=0;for(int i=0;i<=8;++i)navTextW=std::max(navTextW,ImGui::CalcTextSize(su::PageLabel((su::Page)i)).x);
        const float navW=std::min(winSize.x*.34f,std::max(212.f,navTextW+60.f));
        const float contentX=navW+28.f,contentW=winSize.x-contentX-28.f;
        const float settingsScale=aura::ui::dpi::UiScale();
        const float preferredHeader=std::max(aura::ui::dpi::ScalePx(68.f,settingsScale),ImGui::GetFrameHeight()+aura::ui::dpi::ScalePx(30.f,settingsScale));
        const bool compact=su::CompactSettingsFrame(winSize.y,preferredHeader,
            aura::ui::dpi::ScalePx(72.f,settingsScale),ImGui::GetFrameHeight());
        const float headerH=compact ? ImGui::GetFrameHeight()+32.f : preferredHeader;
        const auto pendingChanges = editor.ChangedCount();
        const bool footerHasError = !editor.error.empty();
        char pendingText[128]{};
        if (pendingChanges) {
            std::snprintf(pendingText, sizeof(pendingText), L(SetUX_DChangesPending), static_cast<int>(pendingChanges));
        }
        const std::string footerStatus = footerHasError ? editor.error :
            (pendingChanges ? pendingText : L(SetUX_NoPendingChanges));
        // In short windows reclaim decorative spacing first. Text and controls
        // still use their full measured size, including system DPI.
        const float footerScale = compact ? 1.f : settingsScale;
        const float footerMinButtonH = aura::ui::dpi::ScalePx(38.0f, footerScale);
        const auto footerMinimum = [&](float logicalWidth) {
            return ImVec2(std::min(contentW, aura::ui::dpi::ScalePx(logicalWidth, footerScale)), footerMinButtonH);
        };
        const ImVec2 footerRevertSize = pendingChanges
            ? aura::ui::FittedActionButtonSize(L(SetUX_Revert), footerMinimum(140.0f))
            : ImVec2(0, 0);
        const ImVec2 footerPrimarySize = pendingChanges
            ? aura::ui::FittedActionButtonSize(L(SetUX_Apply), footerMinimum(168.0f))
            : aura::ui::FittedActionButtonSize(L(Done), footerMinimum(100.0f));
        const ImVec2 footerSpacing = ImGui::GetStyle().ItemSpacing;
        const float footerCombinedW = footerRevertSize.x + footerSpacing.x + footerPrimarySize.x;
        const bool footerActionsInline = pendingChanges && footerCombinedW <= contentW;
        const float footerActionsW = footerActionsInline ? footerCombinedW : std::max(footerRevertSize.x, footerPrimarySize.x);
        const float footerActionsH = pendingChanges && !footerActionsInline
            ? footerRevertSize.y + footerSpacing.y + footerPrimarySize.y
            : std::max(footerRevertSize.y, footerPrimarySize.y);
        const bool footerStatusBesideActions = !footerHasError && (!pendingChanges || footerActionsInline) &&
            ImGui::CalcTextSize(footerStatus.c_str()).x + footerSpacing.x + footerActionsW <= contentW;
        const float footerStatusH = ImGui::CalcTextSize(footerStatus.c_str(), nullptr, false, contentW).y;
        const float footerContentH = footerStatusBesideActions
            ? std::max(footerStatusH, footerActionsH)
            : footerStatusH + footerSpacing.y + footerActionsH;
        const float footerBottomInset = compact ? 10.f : aura::ui::dpi::ScalePx(18.0f, settingsScale);
        const float footerH = std::max(aura::ui::dpi::ScalePx(72.0f, footerScale),
            footerContentH + footerBottomInset + (compact ? 10.f : aura::ui::dpi::ScalePx(14.0f, settingsScale)));
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
        su::observation.open=true; su::observation.page=(int)editor.page; su::observation.pending=editor.ChangedCount();
        su::observation.draftVolume=draft.defaultVolume; su::observation.draftRealtime=draft.searchRealtime; su::observation.draftTheme=(int)draft.theme;
        su::observation.prompt=editor.closePrompt;su::observation.bounds={winPos.x,winPos.y,winPos.x+winSize.x,winPos.y+winSize.y};
#endif
        ImGui::GetWindowDrawList()->AddRectFilled(winPos,ImVec2(winPos.x+navW,winPos.y+winSize.y),ImGui::GetColorU32(preview.dialogPanelBG));
        ImGui::SetCursorPos(ImVec2(24,22));
        ImGui::PushFont(GetUIFontEmphasis(),settingsTitlePx); ImGui::TextUnformatted(L(Dlg_Settings)); su::Observe("settings-title"); ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(12,headerH+8));
        ImGui::BeginChild("SettingsNavigation",ImVec2(navW-24,winSize.y-headerH-65),false,ImGuiWindowFlags_NoBackground);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(0,4));
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign,ImVec2(0,.5f));
        // Keep native Selectable focus/activation, then paint the rounded row
        // and inset label inside exactly the same hit rectangle.
        ImGui::PushStyleColor(ImGuiCol_Header,ImVec4(0,0,0,0));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered,ImVec4(0,0,0,0));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,ImVec4(0,0,0,0));
        ImGui::PushStyleColor(ImGuiCol_Text,ImVec4(0,0,0,0));
        const float navigationRowH=std::max(44.f,ImGui::GetTextLineHeight()+20.f);
        constexpr float labelInsetLeft=24.f,labelInsetRight=12.f;
        const float fontSize=ImGui::GetFontSize();
        auto* const regularFont=ImGui::GetFont();
        auto* const emphasisFont=GetUIFontEmphasis();
        auto navTint=[&](float amount){
            return ImVec4(preview.dialogPanelBG.x+(preview.controlAccent.x-preview.dialogPanelBG.x)*amount,
                preview.dialogPanelBG.y+(preview.controlAccent.y-preview.dialogPanelBG.y)*amount,
                preview.dialogPanelBG.z+(preview.controlAccent.z-preview.dialogPanelBG.z)*amount,1.f);
        };
        constexpr su::Page navigationPages[]{
            su::Page::Appearance, su::Page::Audio, su::Page::DawIntegration,
#if defined(_WIN32) || defined(__APPLE__) // parity: shared
            su::Page::Plugins,
#endif
            su::Page::Search, su::Page::Library, su::Page::Interaction, su::Page::Personal, su::Page::Backup,
            su::Page::Diagnostics, su::Page::ExternalAi,
        };
        for (const auto page : navigationPages) {
            const auto i=static_cast<int>(page);
            ImGui::PushID(i);
            const char* label=su::PageLabel(page);
            const float rowWidth=ImGui::GetContentRegionAvail().x;
            const float labelWrapWidth=std::max(1.f,rowWidth-labelInsetLeft-labelInsetRight);
            const ImVec2 labelSize=regularFont->CalcTextSizeA(fontSize,FLT_MAX,labelWrapWidth,label);
            const ImVec2 emphasisSize=emphasisFont->CalcTextSizeA(fontSize,FLT_MAX,labelWrapWidth,label);
            const float rowHeight=navigationRowH+std::max(0.f,std::max(labelSize.y,emphasisSize.y)-fontSize);
            // Keep the painted row, text alignment and hit rectangle together.
            if (ImGui::Selectable(label,editor.page==page,ImGuiSelectableFlags_NoPadWithHalfSpacing,ImVec2(rowWidth,rowHeight))) {editor.page=page;editor.query[0]=0;editor.focusId.clear();editor.highlightId.clear();editor.scrollToTop=true;}
            su::Observe(("nav-"+std::to_string(i)).c_str());
            const auto rowMin=ImGui::GetItemRectMin(),rowMax=ImGui::GetItemRectMax();
            const bool selected=editor.page==page,hovered=ImGui::IsItemHovered();
            const bool pressed=hovered&&ImGui::IsItemActive();
            auto* navDraw=ImGui::GetWindowDrawList();
            if(selected||hovered)navDraw->AddRectFilled(rowMin,rowMax,ImGui::GetColorU32(navTint(pressed?.20f:selected?.14f:.06f)),6.f);
            if(selected){
                const float indicatorH=std::min(20.f,ImGui::GetTextLineHeight());
                const float indicatorY=(rowMin.y+rowMax.y-indicatorH)*.5f;
                navDraw->AddRectFilled(ImVec2(rowMin.x+8,indicatorY),ImVec2(rowMin.x+11,indicatorY+indicatorH),ImGui::GetColorU32(preview.controlAccent),1.5f);
            }
            if(ImGui::IsItemFocused()&&ImGui::GetIO().NavVisible)
                navDraw->AddRect(rowMin,rowMax,ImGui::GetColorU32(preview.controlAccent),6.f,0,1.f);
            auto* const labelFont=selected?emphasisFont:regularFont;
            const ImVec2 labelExtent=selected?emphasisSize:labelSize;
            const ImVec2 labelPos(rowMin.x+labelInsetLeft,rowMin.y+(rowHeight-labelExtent.y)*.5f);
            const ImVec4 labelClip(labelPos.x,rowMin.y,rowMax.x-labelInsetRight,rowMax.y);
            navDraw->AddText(labelFont,fontSize,labelPos,ImGui::GetColorU32(preview.interfaceText),label,nullptr,labelWrapWidth,&labelClip);
            su::ObserveText(("nav-text-"+std::to_string(i)).c_str(),label,labelPos,labelClip,labelExtent);
#ifdef HARKEN_UI_CLIP_CHECK
            ui_clip::Navigation(i, label, labelPos, labelExtent, labelClip);
#endif
            ImGui::PopID();
        }
        ImGui::PopStyleColor(4);ImGui::PopStyleVar(2);ImGui::EndChild();
        ImGui::SetCursorPos(ImVec2(contentX,18));
        const auto searchPalette = harken::toolbar::ResolveSearchPalette(
            preview, preview.dialogBG, preview.frameBgBase, preview.interfaceText);
        harken::toolbar::SearchFieldOptions searchOptions{};
        searchOptions.requestFocus = ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_K);
        searchOptions.minHeight = ImGui::GetFrameHeight();
        const auto search = harken::toolbar::DrawSearchField("##settings-search", L(SetUX_SearchSettingsCtrlK),
            editor.query, sizeof(editor.query), contentW-std::max(52.f,ImGui::GetFrameHeight()+ImGui::GetStyle().ItemSpacing.x), searchPalette, searchOptions);
        su::Observe("search");
        if (search.active) editor.recording=false;
        ImGui::SameLine();
        // Borderless close glyph, including hovered and pressed states.
        const auto xOrigin=ImGui::GetCursorScreenPos();
        const float xSize=ImGui::GetFrameHeight();
        if (ImGui::InvisibleButton("##settings-close",ImVec2(xSize,xSize))) requestClose(); su::Observe("close");
        const float inset=xSize*.33f; const ImU32 xColor=ImGui::GetColorU32(ImGui::IsItemHovered()?ImGuiCol_Text:ImGuiCol_TextDisabled);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(xOrigin.x+inset,xOrigin.y+inset),ImVec2(xOrigin.x+xSize-inset,xOrigin.y+xSize-inset),xColor,1.7f);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(xOrigin.x+xSize-inset,xOrigin.y+inset),ImVec2(xOrigin.x+inset,xOrigin.y+xSize-inset),xColor,1.7f);
        if (editor.page!=su::Page::Interaction || editor.query[0] || !draft.enableShowManagerHotkey) editor.recording=false;
        if (!editor.recording && !editor.hadChildPopup && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetCurrentContext()->OpenPopupStack.Size==ImGui::GetCurrentContext()->BeginPopupStack.Size && ImGui::IsKeyPressed(ImGuiKey_Escape)) requestClose();
        ImGui::SetCursorPos(ImVec2(contentX,headerH));
        // The modal already paints this surface. Painting its translucent
        // background again makes a dark rectangle during theme previews.
        ImGui::BeginChild("SettingsBody",ImVec2(contentW,std::max(1.0f,winSize.y-headerH-footerH)),false,ImGuiWindowFlags_NoBackground);
        if(editor.previousPage!=editor.page || editor.previousSearching!=(editor.query[0]!=0) || editor.scrollToTop)ImGui::SetScrollY(0);
        editor.scrollToTop=false;
        editor.previousPage=editor.page;editor.previousSearching=editor.query[0]!=0;
        auto heading=[&](const char* title){ImGui::PushFont(GetUIFontEmphasis(),settingsBodyPx);ImGui::TextWrapped("%s",title);ImGui::PopFont();ImGui::Separator();};
        // Measure with the same font as the control. For a two-line caption,
        // avoid leaving only punctuation (e.g. the Japanese ellipsis) below.
        auto WrapSettingsCaption=[](const char* label,float available) {
            const float textW=std::max(1.f,std::floor(available));
            const float natural=ImGui::CalcTextSize(label).x;
            if(natural<=textW)return std::string(label);
            std::string result;
            const char* end=label+std::strlen(label);
            for(const char* start=label;start<end;){
                const char* next=ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(),start,end,textW);
                if(start==label && natural<textW*1.5f){
                    const char* split=ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(),start,end,natural*.5f);
                    if(split>start && split<next && ImGui::CalcTextSize(split,end).x<=textW)next=split;
                }
                if(next<=start)next=start+1;
                while(next<end&&(*next&0xc0)==0x80)++next;
                if(!result.empty())result+='\n';
                result.append(start,next);
                while(next<end&&(*next==' '||*next=='\t'))++next;
                start=next;
            }
            return result;
        };
        auto WrapButtonLabel=[&](const char* label,float width) {
            return WrapSettingsCaption(label,width-2.f*ImGui::GetStyle().FramePadding.x);
        };
        // Settings values read as one centered column. The native combo preview is
        // left aligned, so keep the frame and popup and paint the same text centered.
        // What does not fit its control is read by pointing at it.
        auto fullTextTooltip=[&](const char* text){
            const float widest=ImGui::GetMainViewport()->WorkSize.x-48.f;
            const float wrap=std::max(1.f,std::min(widest,ImGui::CalcTextSize(text).x+1.f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(12,8));
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+wrap);
            ImGui::TextUnformatted(text);
            su::Observe("full-text");
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
            ImGui::PopStyleVar();
        };
        auto centeredComboText=[&](const char* text){
            if(!text||!text[0])return;
            const ImVec2 min=ImGui::GetItemRectMin(),max=ImGui::GetItemRectMax();
            const float padY=ImGui::GetStyle().FramePadding.y;
            const float left=min.x+ImGui::GetStyle().FramePadding.x,right=std::max(left,max.x-ImGui::GetFrameHeight());
            const float avail=right-left;
            ImVec2 size=ImGui::CalcTextSize(text);
            const ImVec2 pos(left,min.y+padY);
#ifdef HARKEN_UI_CLIP_CHECK
            ui_clip::Combo(text, pos, size, right);
#endif
            ImGui::PushClipRect(ImVec2(left,min.y),ImVec2(right,max.y),true);
            if(size.x>avail)ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),pos,ImVec2(right,pos.y+size.y),right,text,nullptr,&size);
            else ImGui::GetWindowDrawList()->AddText(ImVec2(pos.x+(avail-size.x)*.5f,pos.y),ImGui::GetColorU32(ImGuiCol_Text),text);
            ImGui::PopClipRect();
            if(size.x>avail && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))fullTextTooltip(text);
        };
        auto combo=[&](int& value,std::initializer_list<const char*> options){
            std::vector<const char*> list(options);bool changed=false;
            const char* preview=value>=0&&value<(int)list.size()?list[value]:"";
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(12,8));
            const bool open=ImGui::BeginCombo("##value","",ImGuiComboFlags_HeightLarge);
            if(open){
                for(int i=0;i<(int)list.size();++i){ImGui::PushID(i);if(ImGui::Selectable(list[i],value==i)){value=i;changed=true;}su::Observe(("option-"+std::to_string(i)).c_str());ImGui::PopID();}
                if(ImGui::IsKeyPressed(ImGuiKey_Escape))ImGui::CloseCurrentPopup();
                ImGui::EndCombo();
            }
            centeredComboText(preview);
            ImGui::PopStyleVar();
            return changed;
        };
        auto stringInput=[&](std::string& value){char buffer[2048]{};std::snprintf(buffer,sizeof(buffer),"%s",value.c_str());if(ImGui::InputText("##value",buffer,sizeof(buffer)))value=buffer;};
        auto themedSelector=[&](int& value,std::string& importedName,const char* editAction=nullptr){
            const std::string preview=importedName.empty()?su::StockLabel(value):importedName;
            auto fitLabel=[](const std::string& text,float maxWidth) {
                if (maxWidth<=0.f || ImGui::CalcTextSize(text.c_str()).x<=maxWidth) return text;
                const char* ellipsis="\xE2\x80\xA6";
                size_t end=text.size();
                while (end>0) {
                    do { --end; } while (end>0 && (static_cast<unsigned char>(text[end]) & 0xC0)==0x80);
                    std::string candidate=text.substr(0,end)+ellipsis;
                    if (ImGui::CalcTextSize(candidate.c_str()).x<=maxWidth) return candidate;
                }
                return std::string(ellipsis);
            };
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(12,8));
            const bool open=ImGui::BeginCombo("##value","");
            if(open){
                for(int i=0;i<5;++i){if(ImGui::Selectable(su::StockLabel(i),value==i && importedName.empty())){value=i;importedName.clear();}su::Observe(("theme-option-"+std::to_string(i)).c_str());}
                const auto& imported=su::ImportedThemes();
                if(!imported.empty()){
                    ImGui::Separator();
                    const float labelMax=ImGui::GetContentRegionAvail().x;
                    for(int i=0;i<(int)imported.size();++i){
                        const std::string& name=imported[i].name;
                        const bool selected=value==5+i && importedName==name;
                        const std::string label=fitLabel(name,labelMax);
                        ImGui::PushID(1000+i);
                        if(ImGui::Selectable(label.c_str(),selected)){value=5+i;importedName=name;}
                        if(ImGui::IsItemHovered() && label!=name)ImGui::SetTooltip("%s",name.c_str());
                        ImGui::PopID();
                        su::Observe(("theme-imported-"+std::to_string(i)).c_str());
                    }
                }
#if AURA_BUILD_DIAGNOSTICS
                if(editAction && ProductEdition::hasFeature("theme_editor")){
                    ImGui::Separator();
                    if(ImGui::MenuItem(L(ThemeSchedule_EditPalette)))requestAction(editAction);
                    su::Observe(editAction);
                }
#endif
                if(ImGui::IsKeyPressed(ImGuiKey_Escape))ImGui::CloseCurrentPopup();
                ImGui::EndCombo();
            }
            centeredComboText(preview.c_str());
            ImGui::PopStyleVar();
        };
        auto transportSwitch=[&](bool& visible,float width){
            const auto origin=ImGui::GetCursorPos();
            ImGui::SetCursorPos(ImVec2(origin.x+std::max(0.f,width-44.f),origin.y));
            ImGui::PushStyleColor(ImGuiCol_Button,ImVec4(0,0,0,0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,ImVec4(0,0,0,0));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,ImVec4(0,0,0,0));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0.f);
            if(ImGui::Button("##visibility-switch",ImVec2(42,24)))visible=!visible;
            ImGui::PopStyleVar();ImGui::PopStyleColor(3);
            auto* dl=ImGui::GetWindowDrawList();
            const auto p=ImGui::GetItemRectMin();
            const ImVec2 end(p.x+42,p.y+24);
            dl->AddRectFilled(p,end,ImGui::GetColorU32(visible?preview.controlAccent:preview.frameBgBase),12.f);
            dl->AddRect(p,end,ImGui::GetColorU32(ImGui::IsItemHovered()?preview.interfaceText:preview.chromeBorder),12.f);
            dl->AddCircleFilled(ImVec2(p.x+(visible?30.f:12.f),p.y+12.f),8.f,ImGui::GetColorU32(preview.interfaceText));
            if(ImGui::IsItemFocused()&&ImGui::GetIO().NavVisible)
                dl->AddRect(ImVec2(p.x-2,p.y-2),ImVec2(end.x+2,end.y+2),ImGui::GetColorU32(preview.controlAccent),14.f,0,2.f);
        };
#include "SettingsDawFields.inl"
#include "SettingsDiagnosticExport.inl"
        auto drawEntry=[&](const su::Entry& entry,bool trailingSeparator=true,float rightInset=0.f){
            const auto& id=entry.id;
            if (!su::Available(entry,AURA_BUILD_DIAGNOSTICS!=0,draft.themeScheduleMode!=schedule::Mode::Off,kEnableLufsUiAndDetection)) return;
#if defined(_WIN32) || defined(__APPLE__)
            if (id=="daw-reaper-install") { drawReaperInstallAction(); return; }
            if (const auto dawIndex=su::FindSettingsDawPresetIndex(id); dawIndex<su::kSettingsDawPresets.size()) {
                drawDawCard(entry,dawIndex); return;
            }
#endif
            const float rowY=ImGui::GetCursorPosY(), rowX=ImGui::GetCursorPosX();
            ImGui::PushID(id.c_str());
            if(editor.focusId==id){ImGui::SetScrollHereY(.25f);editor.focusId.clear();}
            const float rowW=ImGui::GetContentRegionAvail().x-rightInset;
            const char* entryLabel=entry.Label((int)g_currentLanguage);
            const std::string hotkeyLabel=id!="hotkey" ? std::string{} :
                (editor.recording ? L(Set_ListeningKeys) : draft.showManagerHotkey.toString());
            const auto widthOf=[](const char* caption){return aura::ui::FittedActionButtonSize(caption).x;};
            const float actionWidth=[&]() -> float {
                if(id=="themeEditor")return std::max(widthOf(L(Set_EditTheme)),widthOf(L(SetUX_ImportTheme)));
                if(id=="dictionary")return widthOf(L(SetUX_EditThesaurus));
                if(id=="database")return widthOf(L(Set_OpenDBFolder));
                if(id=="maintenance")return widthOf(L(SetUX_MaintenanceTools));
                if(id=="hotkey")return std::max(widthOf(hotkeyLabel.c_str()),widthOf(L(Set_ClearHotkey2)));
                if(id=="shortcuts")return widthOf(L(SetUX_EditShortcuts));
                if(id=="avatar")return 48.f+12.f+widthOf(L(SetUX_EditAvatar));
                if(id=="export")return widthOf(L(Set_ExportSettings));
                if(id=="import")return widthOf(L(Set_ImportSettings));
                if(id=="resetAll")return widthOf(L(Set_ResetAllDefaults));
                if(id=="resetTheme")return widthOf(L(Set_RestoreDefaultTheme));
                if(id=="diagnosticTools")return widthOf(L(SetUX_LogTools));
                if(entry.page==su::Page::DawIntegration && id!="daw-reaper-install"){
                    const float check=ImGui::GetFrameHeight()+ImGui::GetStyle().ItemInnerSpacing.x;
                    return std::max(check+ImGui::CalcTextSize(L(DawPrefs_EnableSend)).x,
                        widthOf(L(DawPrefs_Browse))+ImGui::GetStyle().ItemSpacing.x+widthOf(L(DawPrefs_Clear)));
                }
                return 0.f;
            }();
            const auto columns=su::ResolveFieldColumns(rowW,ImGui::CalcTextSize(entryLabel).x,actionWidth);
            const float controlW=columns.controlWidth;
            const float controlX=rowX+rowW-(columns.stacked?0.f:controlW);
            ImGui::AlignTextToFramePadding();
            aura::ui::BeginSettingsSearchHighlight(editor.highlightId==id?editor.highlightQuery.c_str():"",entryLabel,entry.keywords.c_str());
            ImGui::PushTextWrapPos(controlX-20);aura::ui::DrawSettingsSearchableLabel(entryLabel);ImGui::PopTextWrapPos();
#ifdef HARKEN_UI_CLIP_CHECK
            ui_clip::FieldLabel(id, entryLabel, controlX-20);
#endif
            if(id=="systemFont")su::Observe("system-font-preview");
            {
                const auto labelMin=ImGui::GetItemRectMin();
                const auto clipMin=ImGui::GetWindowDrawList()->GetClipRectMin();
                const auto clipMax=ImGui::GetWindowDrawList()->GetClipRectMax();
                su::ObserveText(("label-"+id).c_str(),entryLabel,labelMin,
                    ImVec4(clipMin.x,clipMin.y,clipMax.x,clipMax.y),ImGui::GetFont(),ImGui::GetFontSize());
            }
            aura::ui::EndSettingsSearchHighlight();
            if(id=="themeEditor"){
                if(ImGui::CalcTextSize(entryLabel).x+12.f+ImGui::CalcTextSize(L(SetUX_ThemeDownloadLink)).x<=controlX-rowX-20.f)
                    ImGui::SameLine(0,12);
                ImGui::PushTextWrapPos(controlX-20.f);
                ImGui::PushStyleColor(ImGuiCol_Text,preview.controlAccent);
                ImGui::TextUnformatted(L(SetUX_ThemeDownloadLink));
                if(ImGui::IsItemHovered())ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if(ImGui::IsItemClicked())Platform::OpenUrl("https://harkensearch.xd.com");
                su::Observe("theme-download-link");
                ImGui::PopStyleColor();
                ImGui::PopTextWrapPos();
            }
            const float labelBottom=ImGui::GetCursorPosY();
            ImGui::SetCursorPos(columns.stacked?ImVec2(rowX,labelBottom):ImVec2(controlX,rowY));
            ImGui::SetNextItemWidth(controlW-2);
            auto actionButton=[&](const char* label,const char* action){
                const auto caption=WrapButtonLabel(label,std::min(controlW-2.f,ImGui::GetContentRegionAvail().x));
                if(aura::ui::ActionButton(caption.c_str()))requestAction(action);
            };
            ImGui::BeginGroup();ImGui::PushTextWrapPos(rowX+rowW-2);
            if (entry.page==su::Page::DawIntegration) {
                drawDawFields(id,controlW);
            } else {
#include "SettingsFields.inl"
            }
            ImGui::PopTextWrapPos();ImGui::EndGroup();
            su::Observe(id.c_str());
            const float bottom=std::max(labelBottom,ImGui::GetCursorPosY());
            ImGui::SetCursorPos(ImVec2(rowX,std::max(rowY+42.f,bottom)));
            if(id=="diagnosticExport") drawDiagnosticExportStatus(rowX+rowW-2);
            if(trailingSeparator){
                // An inset row keeps its separator inside the same column as the text,
                // otherwise the line would run under the card's right padding.
                const ImVec2 line=ImGui::GetCursorScreenPos();
                if(rightInset>0.f)ImGui::PushClipRect(ImVec2(line.x-1.f,line.y-1.f),ImVec2(line.x+rowW,line.y+3.f),true);
                ImGui::Separator();
                if(rightInset>0.f)ImGui::PopClipRect();
            }
            ImGui::PopID();
        };
        const bool searching=editor.query[0]!=0;
        if(searching){
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(0,10));
            ImGui::TextDisabled("%s",L(SetUX_SEARCHRESULTS));
            auto results=su::Search(editor.query,AURA_BUILD_DIAGNOSTICS!=0,draft.themeScheduleMode!=schedule::Mode::Off,kEnableLufsUiAndDetection);
#if defined(_WIN32) || defined(__APPLE__)
            su::AppendReaperFieldSearchResults(results,editor.query);
#endif
            bool found=!results.empty();
#if defined(_WIN32) || defined(__APPLE__) // parity: shared
            const auto words=su::QueryWords(editor.query);
            for(const auto& plugin:g_plugins->host.Plugins()){
                if(!PluginHasSettings(plugin)||words.empty())continue;
                const auto& name=plugin.manifest.name;
                for(const auto& field:plugin.manifest.settings){
                    if(!su::ContainsAll(name.zh+" "+name.en+" "+field.group.zh+" "+field.group.en+" "+field.label.zh+" "+field.label.en+" "+field.label.ja,words))continue;
                    found=true;
                    const std::string label=field.label.In(PluginLanguage())+"  >  "+name.In(PluginLanguage())+"##"+plugin.id+field.key;
                    if(ImGui::Selectable(label.c_str(),false,0,ImVec2(0,42))){editor.page=su::Page::Plugins;editor.plugin=plugin.id;editor.focusId="plugin."+plugin.id+"."+field.key;editor.query[0]=0;}
                    su::Observe(("result-plugin."+plugin.id+"."+field.key).c_str());
                }
            }
#endif
            if(!found) ImGui::TextWrapped("%s",L(SetUX_NoSettingsFoundTryVolumeFontOrShortcut));
            for(const auto* entry:results){
                ImGui::PushID(entry->id.c_str());
                const std::string label=std::string(entry->Label((int)g_currentLanguage))+"  >  "+su::PageLabel(entry->page);
                if(ImGui::Selectable(label.c_str(),false,0,ImVec2(0,42))){editor.page=entry->page;editor.focusId=entry->id;editor.highlightId=entry->id;editor.highlightQuery=editor.query;editor.query[0]=0;}
                su::Observe(("result-"+entry->id).c_str());ImGui::PopID();
            }
            ImGui::PopStyleVar();
        }else{
            ImGui::TextDisabled("%s",L(SetUX_PREFERENCES));
            ImGui::PushFont(GetUIFontEmphasis(),settingsTitlePx);
            ImGui::TextWrapped("%s",su::PageLabel(editor.page));su::Observe("page-title");
            ImGui::PopFont();ImGui::Dummy(ImVec2(0,8));
            if(editor.page==su::Page::ExternalAi){
#include "ExternalAiSettingsPage.inl"
#if defined(_WIN32) || defined(__APPLE__) // parity: shared
            }else if(editor.page==su::Page::Plugins){
#include "SettingsPluginsPage.inl"
#endif
            }else if(editor.page==su::Page::Common){
                for(const auto& group:std::vector<std::pair<const char*,std::vector<std::string>>>{
                    {L(SetUX_Listening),{"device","volume","normalize"}},
                    {L(SetUX_Interface),{"theme","uiScale","systemFont"}},
                    {L(SetUX_YourWorkflow),{"searchMode","remember","closeAction"}}}){
                    heading(group.first);for(const auto& id:group.second){const auto it=std::find_if(su::Catalog().begin(),su::Catalog().end(),[&](const auto& e){return e.id==id;});if(it!=su::Catalog().end())drawEntry(*it);}
                }
            }else{
                for(const auto& entry:su::Catalog())if(entry.page==editor.page && entry.group==0){
                    if(entry.id=="transportMono"){
                        const bool transportFocus = editor.focusId=="transportMono"||editor.focusId=="transportReverse"||editor.focusId=="transportPan"||editor.focusId=="transportSoundstage"||editor.focusId=="transportEQ";
                        const auto isTransport=[](const std::string& id){
                            return id=="transportMono"||id=="transportReverse"||id=="transportPan"||id=="transportSoundstage"||id=="transportEQ";
                        };
                        ImGui::Dummy(ImVec2(0,12));
                        heading(L(SetUX_TransportEffectVisibility));
                        ImGui::TextWrapped("%s",L(SetUX_TransportEffectHint));
                        ImGui::Dummy(ImVec2(0,2));
                        if(transportFocus){ImGui::SetScrollHereY(.25f);editor.focusId.clear();}
                        // The five switches read as one block: a slightly lighter
                        // surface groups them without adding a border per row.
                        auto* groupDraw=ImGui::GetWindowDrawList();
                        groupDraw->ChannelsSplit(2);groupDraw->ChannelsSetCurrent(1);
                        const ImVec2 groupMin=ImGui::GetCursorScreenPos();
                        const float groupRight=groupMin.x+ImGui::GetContentRegionAvail().x;
                        // ImGui draws a child's scrollbar with that child's decorations, i.e.
                        // before this frame's content, so the card must not bleed past the
                        // content column or it hides the drag track. Instead of collapsing the
                        // card's padding (which pressed text, switches and separators onto the
                        // grey edge), the rows give back the same 14 px on the right while the
                        // body scrolls: the padding stays symmetric in both scroll states and
                        // the right edge still stops before the gutter.
                        const bool bodyScrolls=ImGui::GetCurrentWindow()->ScrollbarSizes.x>0.f;
                        const float cardBleed=14.f;
                        const float cardRightBleed=bodyScrolls?0.f:cardBleed;
                        const float rowInset=bodyScrolls?cardBleed:0.f;
                        for(const auto& row:su::Catalog())
                            if(row.page==editor.page&&isTransport(row.id))drawEntry(row,row.id!="transportEQ",rowInset);
                        const ImVec2 groupCursor=ImGui::GetCursorScreenPos();
                        groupDraw->ChannelsSetCurrent(0);
                        const ImVec4& groupBase=preview.dialogBG;
                        const ImVec4& groupTint=preview.interfaceText;
                        const ImVec4 groupFill(groupBase.x+(groupTint.x-groupBase.x)*.07f,groupBase.y+(groupTint.y-groupBase.y)*.07f,groupBase.z+(groupTint.z-groupBase.z)*.07f,1.f);
                        // Bleed past the content column so the fill reads as a padded card,
                        // but keep the body's vertical clipping: a short or scrolled body
                        // must never paint the fill over the search row or footer.
                        const ImVec2 bodyClipMin=groupDraw->GetClipRectMin();
                        const ImVec2 bodyClipMax=groupDraw->GetClipRectMax();
                        const ImVec2 groupFillMin(groupMin.x-cardBleed,groupMin.y-11.f);
                        const ImVec2 groupFillMax(groupRight+cardRightBleed,groupCursor.y-2.f);
                        ImGui::PushClipRect(ImVec2(groupMin.x-cardBleed,bodyClipMin.y),ImVec2(groupRight+cardRightBleed,bodyClipMax.y),false);
                        groupDraw->AddRectFilled(groupFillMin,groupFillMax,ImGui::GetColorU32(groupFill),10.f);
                        ImGui::PopClipRect();
                        groupDraw->ChannelsMerge();
                        ImGui::Dummy(ImVec2(0,6));
                        continue;
                    }
                    if(entry.id=="externalAi")continue;
                    if(entry.id=="transportReverse"||entry.id=="transportPan"||entry.id=="transportSoundstage"||entry.id=="transportEQ")continue;
                    drawEntry(entry);
                }
                for(int group=1;group<=6;++group){
                    const bool has=std::any_of(su::Catalog().begin(),su::Catalog().end(),[&](const auto& e){return e.page==editor.page && e.group==group;});if(!has)continue;
                    if(!editor.focusId.empty()){const auto target=std::find_if(su::Catalog().begin(),su::Catalog().end(),[&](const auto& e){return e.id==editor.focusId;});if(target!=su::Catalog().end()&&target->group==group)ImGui::SetNextItemOpen(true);}
                    const char* label=group==1?L(SetUX_WaveformSpectrumMeters):group==2?L(SetUX_DisplayDetails):group==3?L(SetUX_AdvancedAudio):group==4?L(SetUX_ChannelsMonitoring):group==5?L(SetUX_CustomPerformance):L(SetUX_DragSystemIntegration);
                    const float arrow=ImGui::GetFontSize()+3.f*ImGui::GetStyle().FramePadding.x;
                    const auto caption=WrapSettingsCaption(label,ImGui::GetContentRegionAvail().x-arrow);
                    // Keep the original ID when a resize changes the number of lines.
                    if(ImGui::TreeNodeEx(label,ImGuiTreeNodeFlags_CollapsingHeader,"%s",caption.c_str()))
                        for(const auto& entry:su::Catalog())if(entry.page==editor.page && entry.group==group)drawEntry(entry);
                }
            }
        }
        ImGui::Dummy(ImVec2(0,20));ImGui::EndChild();
        ImGui::SetCursorPos(ImVec2(contentX,winSize.y-footerH));ImGui::Separator();
        const float footerTop = winSize.y - footerBottomInset - footerContentH;
        const float statusY = footerTop +
            (footerStatusBesideActions ? (footerContentH - footerStatusH) * 0.5f : 0.0f);
        ImGui::SetCursorPos(ImVec2(contentX, statusY));
        ImGui::PushTextWrapPos(contentX + contentW);
        if (footerHasError || pendingChanges) ImGui::TextUnformatted(footerStatus.c_str());
        else ImGui::TextDisabled("%s", footerStatus.c_str());
        su::Observe("footer-status");
        if (footerHasError) su::Observe("save-error");
        ImGui::PopTextWrapPos();

        const auto footerActionX = [&](float width) { return contentX + std::max(0.0f, contentW - width); };
        const float actionsY = footerTop + (footerStatusBesideActions
            ? (footerContentH - footerActionsH) * 0.5f
            : footerStatusH + footerSpacing.y);
        if (pendingChanges) {
            ImGui::SetCursorPos(ImVec2(footerActionX(footerActionsInline ? footerActionsW : footerRevertSize.x), actionsY));
            if (aura::ui::ActionButton(L(SetUX_Revert), footerRevertSize, aura::ui::ButtonVariant::Quiet)) editor.Reset(state);
            su::Observe("revert");
            if (footerActionsInline) ImGui::SameLine();
            else ImGui::SetCursorPosX(footerActionX(footerPrimarySize.x));
            if (aura::ui::ActionButton(L(SetUX_Apply), footerPrimarySize, aura::ui::ButtonVariant::PrimarySearch)) apply();
            su::Observe("apply");
        } else {
            ImGui::SetCursorPos(ImVec2(footerActionX(footerPrimarySize.x), actionsY));
#ifdef HARKEN_UI_CLIP_CHECK
            const char* doneLabel = ui_clip::DoneLabel(L(Done));
            if (aura::ui::ActionButton(doneLabel, footerPrimarySize)) requestClose();
#else
            if (aura::ui::ActionButton(L(Done), footerPrimarySize)) requestClose();
#endif
            su::Observe("done");
        }
        if(editor.closePrompt)ImGui::OpenPopup("###SettingsUnsaved");
        ImGui::SetNextWindowSize(ImVec2(520,0),ImGuiCond_Appearing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(24,24));
        if(ImGui::BeginPopupModal("###SettingsUnsaved",nullptr,ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoTitleBar)){
            ImGui::TextUnformatted(L(SetUX_UnappliedChanges));
            ImGui::TextWrapped("%s",editor.closeAfterPrompt?L(SetUX_ApplyOrDiscardYourChangesBeforeClosing):
                L(SetUX_ThisToolSavesSeparatelyApplyOrDiscardTheCurrentChangesFirst));
            if(!editor.error.empty())ImGui::TextWrapped("%s",editor.error.c_str());
            if(aura::ui::ActionButton(L(SetUX_KeepEditing))){editor.closePrompt=false;editor.action.clear();ImGui::CloseCurrentPopup();}su::Observe("keep-editing");
            if(aura::ui::ActionButton(editor.closeAfterPrompt?L(SetUX_DiscardClose):L(SetUX_DiscardContinue))){editor.Reset(state);editor.closePrompt=false;ImGui::CloseCurrentPopup();if(editor.closeAfterPrompt)editor.open=false;}su::Observe("discard");
            if(aura::ui::ActionButton(editor.closeAfterPrompt?L(SetUX_ApplyClose):L(SetUX_ApplyContinue),ImVec2(0,0),aura::ui::ButtonVariant::PrimarySearch))if(apply()){editor.closePrompt=false;ImGui::CloseCurrentPopup();if(editor.closeAfterPrompt)editor.open=false;}su::Observe("apply-close");
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
        if(!editor.open){ImGui::CloseCurrentPopup();MarkSettingsDirty(state);}
#include "SettingsActions.inl"
#if defined(_WIN32) || defined(__APPLE__) // parity: shared
        if(editor.open && !editor.closePrompt && editor.action=="update-harken"){
            editor.action.clear();state.showUpdateCenter=true;editor.open=false;ImGui::CloseCurrentPopup();
        }
        if(RunPlugins(state) && editor.open) requestAction("update-harken");
#endif
        editor.hadChildPopup=ImGui::GetCurrentContext()->OpenPopupStack.Size>ImGui::GetCurrentContext()->BeginPopupStack.Size;
        ImGui::PopFont();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(5);ImGui::PopStyleColor(10);
    if (editor.open && !editor.closePrompt && editor.action=="import-theme") {
        editor.action.clear();
        if (ImportThemeFromSettings(state, editor.themeImportResult)) editor.Reset(state);
    }
    // RenderUI continues with the file list and other main panels after this
    // block. Resume the draft overlay for those draws, then end it after RenderUI.
    if(resumeAppearancePreview)su::BeginAppearancePreview(state);
}
