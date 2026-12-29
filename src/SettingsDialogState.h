#pragma once
#include "AppState.h"
#include "ExternalAiClientLink.h"
#include "ExternalAiPlaylistBridge.h"
#include "ExternalAiPlaylistService.h"
#include "ExternalAiAuthorizationStore.h"
#include "Localization.h"
#include "imgui_internal.h"
#include "PreferenceDraft.h"
#include "PreferencePreview.h"
#include "SettingsCatalog.h"
#ifdef HARKEN_UI_CLIP_CHECK
#include "../tools/ui_clip_check/Probe.h"
#endif
#include "ShowManagerHotkeyInput.h"
#include "SettingsDawTargets.h"
#include "SettingsLayout.h"
#include "BuiltinThemeScheme.h"
#include "ThemeSchedule.h"
#include "ThemeSchedulePaletteCodec.h"
#include <atomic>
#include "ThemeLibraryFiles.h"
#include "platform/filesystem.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

extern std::string g_appSettingsPathUtf8;

namespace harken::settings {
inline unsigned avatarImageRevision=0;

// External AI page: the authorization document is saved on its own, not through
// the preferences draft, so the page keeps the loaded library and its edited
// grants here between frames.
struct ExternalAiPageState {
    std::string databasePath;
    std::string libraryId;
    std::string documentPath;
    HarkenSearch::ExternalAiSettings settings;
    bool loaded = false;
    bool dirty = false;
    std::string status;
    std::string error;
    bool detailsOpen = false;
    std::string linkStatus;
    double linkStatusUntil = 0.0;
    double statusUntil = 0.0;
};
inline ExternalAiPageState& ExternalAiPage() { static ExternalAiPageState state; return state; }
inline const char* PageLabel(Page page) {
    switch (page) {
    case Page::Common: return L(SetUX_Common);
    case Page::Appearance: return L(SetUX_Appearance);
    case Page::Audio: return L(SetUX_AudioPlayback);
    case Page::DawIntegration: return L(SetUX_DawIntegration);
    case Page::Search: return L(SetUX_SearchThesaurus);
    case Page::Library: return L(SetUX_LibraryScanning);
    case Page::Interaction: return L(SetUX_ControlsShortcuts);
    case Page::Personal: return L(SetUX_ProfileExport);
    case Page::Backup: return L(SetUX_BackupRestore);
    case Page::ExternalAi: return L(SetUX_ExternalAiMcp);
    case Page::Diagnostics: return L(SetUX_DiagnosticsLogs);
    case Page::Plugins: return L(Plugins_Title);
    }
    return "";
}
inline const std::array<AppTheme,5> StockThemes{AppTheme::Dark, AppTheme::RoseCedar, AppTheme::LapisBlue, AppTheme::Ocean, AppTheme::JadeMist};

// Imported themes are snapshotted from the same library folder used by theme
// import; a broken or removed file is skipped, never fatal to the settings page.
struct ImportedTheme {
    std::string name;
    ThemeColorScheme scheme;
};
inline std::vector<ImportedTheme>& ImportedThemes() {
    static std::vector<ImportedTheme> themes;
    return themes;
}
inline void RefreshImportedThemes() {
    auto& themes = ImportedThemes();
    themes.clear();
    if (g_appSettingsPathUtf8.empty()) return;
    const auto libraryDir = theme_library::LibraryDirectory(std::filesystem::u8path(g_appSettingsPathUtf8));
    for (const auto& path : theme_library::ListThemes(libraryDir)) {
        std::string text;
        if (!Platform::FileSystem::ReadFileBinaryText(path.u8string(), text)) continue;
        std::string colorsJson;
        if (!ThemeColors::filterImportColors(text, colorsJson)) continue;
        ThemeColorScheme scheme{};
        if (!ThemeColors::importFromJSON(colorsJson, scheme)) continue;
        const std::string name = path.stem().u8string();
        if (std::any_of(themes.begin(), themes.end(), [&](const ImportedTheme& theme) { return theme.name == name; }))
            continue;
        themes.push_back({name, scheme});
    }
}
inline const char* StockLabel(int index) {
    const LStr labels[]{LStr::Set_ThemeDark,LStr::Set_ThemeRoseCedar,LStr::Set_ThemeLapisBlue,LStr::Set_ThemeOcean,LStr::Set_ThemeJadeMist};
    if (index >= 0 && index < 5) return GetLocalizedString(labels[index]);
    const auto& imported = ImportedThemes();
    const int importedIndex = index - 5;
    if (importedIndex >= 0 && importedIndex < (int)imported.size()) return imported[importedIndex].name.c_str();
    return L(Set_ThemeCustom);
}
inline bool ResolveSchedulePalette(int index, const std::string& importedName, ThemeColorScheme& out) {
    if (index >= 0 && index < 5) {
        out = MakeBuiltinScheme(StockThemes[index]);
        return true;
    }
    if (!importedName.empty()) {
        const auto& imported = ImportedThemes();
        const auto found = std::find_if(imported.begin(), imported.end(), [&](const ImportedTheme& theme) { return theme.name == importedName; });
        if (found == imported.end()) return false;
        out = found->scheme;
        return true;
    }
    return false;
}
inline int PaletteIndex(theme_schedule::Period period) {
    const auto& palette = theme_schedule::Palette(period);
    const auto& savedName = theme_schedule::ImportedThemeName(period);
    const auto& imported = ImportedThemes();
    // A named snapshot keeps its identity even when another theme has the same colors.
    if (!savedName.empty()) {
        for (int i=0;i<(int)imported.size();++i)
            if (imported[i].name == savedName && theme_schedule::PalettesEqual(palette, imported[i].scheme)) return 5 + i;
        return -1;
    }
    for (int i=0;i<5;++i) if (theme_schedule::PalettesEqual(palette,MakeBuiltinScheme(StockThemes[i]))) return i;
    for (int i=0;i<(int)imported.size();++i)
        if (theme_schedule::PalettesEqual(palette, imported[i].scheme)) return 5 + i;
    return -1;
}
struct RuntimeValues {
    bool spectrum = false;
    int fft = 2048;
    float blend = .5f;
    bool split = false;
    int threads = 0;
    int day = -1, night = -1;
    std::string dayImported, nightImported;
};
inline RuntimeValues CaptureRuntime(const AppState& state) {
    RefreshImportedThemes();
    RuntimeValues value{state.showSpectrogram, state.spectrogramFFTSize, state.spectrogramBlend,
        state.spectrogramSplit, state.scanWorkerThreads,
        theme_schedule::Ready() ? PaletteIndex(theme_schedule::Period::Day) : -1,
        theme_schedule::Ready() ? PaletteIndex(theme_schedule::Period::Night) : -1};
    const auto& imported = ImportedThemes();
    if (value.day >= 5 && value.day - 5 < (int)imported.size()) value.dayImported = imported[value.day - 5].name;
    if (value.night >= 5 && value.night - 5 < (int)imported.size()) value.nightImported = imported[value.night - 5].name;
    return value;
}
inline void WriteRuntime(AppState& state, const RuntimeValues& value) {
    state.showSpectrogram=value.spectrum; state.spectrogramFFTSize=value.fft;
    state.spectrogramBlend=value.blend; state.spectrogramSplit=value.split;
    state.scanWorkerThreads=value.threads;
}
inline PreferencePreview<AppSettings>& AppearancePreview() {
    static PreferencePreview<AppSettings> preview{
        {[](const AppSettings& a,const AppSettings& b){return a.theme==b.theme && a.useCustomColors==b.useCustomColors;},
         [](AppSettings& a,const AppSettings& b){a.theme=b.theme;a.useCustomColors=b.useCustomColors;}},
        Field(&AppSettings::readingFontSize),Field(&AppSettings::listFontSize),Field(&AppSettings::uiScalePercent),
        Field(&AppSettings::uiFontFamilies),
        {[](const AppSettings& a,const AppSettings& b){return a.rowHeight==b.rowHeight && a.listDensity==b.listDensity;},
         [](AppSettings& a,const AppSettings& b){a.rowHeight=b.rowHeight;a.listDensity=b.listDensity;}}
    };
    return preview;
}
inline AppSettings CaptureSettings(const AppState& state) {
    auto settings=AppearancePreview().ForPersistence(state.settings);
    if (const auto manual=theme_schedule::ManualAppearanceForSettings(state)) {
        settings.theme=manual->theme; settings.useCustomColors=manual->useCustomColors;
    }
    return settings;
}
struct Editor {
    PreferenceDraft<AppSettings> app{
#define PREF(name) Field(&AppSettings::name)
        PREF(audioOutputDeviceIndex),PREF(audioOutputDeviceName),PREF(audioPeriodSizeMs),PREF(transportEffectVisibility),PREF(listeningMode),PREF(autoplayFolderOnClick),
        PREF(defaultVolume),PREF(loudnessNormEnabled),PREF(loudnessNormTargetLUFS),PREF(fadeInOutEnabled),PREF(fadeInOutMs),
        PREF(skipLeadingSilence),PREF(silenceThresholdDb),PREF(defaultPitch),PREF(pitchRange),
        PREF(monitorLayout),PREF(downmixMode),PREF(downmixCenterDb),PREF(downmixSurroundDb),PREF(binauralMonitor),
        PREF(theme),PREF(themeScheduleMode),PREF(useCustomColors),PREF(language),PREF(readingFontSize),PREF(listFontSize),PREF(uiScalePercent),PREF(rowHeight),PREF(listDensity),
        PREF(uiFontFamilies),
        PREF(showFileExtension),PREF(waveformDisplayMode),PREF(waveformStyle),PREF(miniWaveformRmsBodyStyle),PREF(meterChannelLayout),
        PREF(showLoudnessMeter),PREF(showRMSMeter),PREF(showTruePeakMeter),PREF(showClickRipple),
        PREF(showMilliseconds),PREF(showFrameNumber),PREF(defaultFrameRate),PREF(searchRealtime),PREF(suggestSourceMode),PREF(autoRenameTabBySearch),
        PREF(memoryProfile),PREF(fpsLimit),PREF(thumbnailMaxResolution),PREF(threadLimit),PREF(similarityAnalysisConcurrency),PREF(autoReconcileOnStartup),
        PREF(idleAssetBackfillEnabled),PREF(idleAssetBackfillDelayMinutes),PREF(rememberLastFolder),PREF(closeButtonAction),
        PREF(showGuidedMode),PREF(suppressConfirmDialogs),PREF(enableShowManagerHotkey),
        Field(&AppSettings::showManagerHotkey,[](const KeyBinding& a,const KeyBinding& b){return a.key==b.key && a.ctrl==b.ctrl && a.alt==b.alt && a.shift==b.shift;}),
        PREF(hideWindowOnDrag),PREF(hideWindowOnDragDelayMs),PREF(pausePlaybackOnDragStart),PREF(folderTreePathMode),
        PREF(userName),PREF(defaultExportPath),PREF(keepHarkenSearchOutputProcessingSuffix),
#ifdef __APPLE__
        PREF(preventDiskIdleWhileOpen),
#endif
        PREF(diagnosticMode),PREF(showDiagnosticOverlay)
#undef PREF
    };
    PreferenceDraft<RuntimeValues> runtime{Field(&RuntimeValues::spectrum),Field(&RuntimeValues::fft),Field(&RuntimeValues::blend),
        Field(&RuntimeValues::split),Field(&RuntimeValues::threads),Field(&RuntimeValues::day),Field(&RuntimeValues::night),
        Field(&RuntimeValues::dayImported),Field(&RuntimeValues::nightImported)};
    DawTargetDraft dawTargets;
    bool reaperInstallConsent=false;
#if defined(_WIN32) || defined(__APPLE__)
    bool reaperConfigOpen=false, reaperDiagnosticsOpen=false, reaperFocusPath=false;
    std::string reaperDetectedPath, reaperConsentDestination;
#endif
    bool open=false, closePrompt=false, closeAfterPrompt=false, recording=false, resetAll=false;
    Page page=Page::Common;
    Page previousPage=Page::Common;
    bool previousSearching=false, hadChildPopup=false, scrollToTop=false;
    char query[256]{};
    std::string focusId, highlightId, highlightQuery, error, action;
    std::string themeImportResult;
    std::string clearSimilarTarget;
    bool clearSimilarConfirm=false;
    int64_t clearSimilarResult=-2;
    std::vector<OutputDeviceInfo> devices;
    std::vector<uint8_t> deviceIdentity, baselineDeviceIdentity;
    bool deviceEdited=false;
    std::string plugin;        // whose card is unfolded
    ImVec2 workSize;           // of the window the dialog was last drawn in
    std::string pluginRemoval; // waiting for the user to confirm
    std::map<std::string,std::string> pluginEdits; // settings of plugins, not applied yet
    std::map<std::string,std::vector<std::pair<std::string,std::string>>> pluginOptions;
    std::map<std::string,std::string> pluginNumbers; // as typed; kept while something else is chosen
    void Reset(const AppState& state) { app.Begin(CaptureSettings(state)); runtime.Begin(CaptureRuntime(state)); dawTargets.Begin(state.settings.dawTargets); reaperInstallConsent=false; deviceIdentity=state.audioEngine.getCurrentOutputDeviceId(); baselineDeviceIdentity=deviceIdentity; deviceEdited=false; error.clear(); recording=false; resetAll=false; clearSimilarTarget.clear(); clearSimilarConfirm=false; clearSimilarResult=-2; pluginEdits.clear(); pluginOptions.clear(); pluginNumbers.clear(); pluginRemoval.clear(); }
    size_t ChangedCount() const { return pluginEdits.size()+app.ChangedCount()+runtime.ChangedCount()+dawTargets.ChangedCount()+(resetAll ? 1 : 0)+(deviceEdited&&deviceIdentity!=baselineDeviceIdentity ? 1 : 0); }
};
inline Editor& SettingsEditor() { static Editor editor; return editor; }
inline std::atomic<int>& QaRequestedSettingsPage() { static std::atomic<int> page{-1}; return page; }
#if defined(_WIN32) || defined(__APPLE__)
inline void AppendReaperFieldSearchResults(std::vector<const Entry*>& results,const char* query) {
    static const Entry fields[]{
        {"daw-reaper",Page::DawIntegration,0,LStr::DawPrefs_ReaperPath,u8"路径 根目录 path folder パス"},
        {"daw-reaper-enabled",Page::DawIntegration,0,LStr::DawPrefs_ReaperSend,u8"启用 发送 enable send 送信"},
        {"daw-reaper-diagnostic",Page::DawIntegration,0,LStr::DawPrefs_ReaperDiagnostics,u8"诊断 脱敏 检测 diagnostic check 診断"},
        {"daw-reaper-install",Page::DawIntegration,0,LStr::DawPrefs_Component,u8"安装 组件 插件 install component インストール"},
    };
    std::istringstream stream(FoldAscii(query));
    std::vector<std::string> tokens;
    for (std::string token;stream>>token;) tokens.push_back(std::move(token));
    for (const auto& field:fields) {
        const auto keywords=FoldAscii(field.keywords);
        const auto haystack=FoldAscii(field.zh+" "+field.en+" "+field.ja+" "+keywords);
        const auto matches=[&](const auto& token){return haystack.find(token)!=std::string::npos;};
        if (!std::any_of(tokens.begin(),tokens.end(),[&](const auto& token){return keywords.find(token)!=std::string::npos;}) ||
            !std::all_of(tokens.begin(),tokens.end(),matches)) continue;
        const auto existing=std::find_if(results.begin(),results.end(),[&](const Entry* entry){return entry->id==field.id;});
        if (existing==results.end()) results.push_back(&field);
        else *existing=&field;
    }
}
#endif
inline void BeginAppearancePreview(AppState& state) {
    auto& editor=SettingsEditor();
    if(editor.open)AppearancePreview().Begin(state.settings,editor.app.Baseline(),editor.app.Value());
}
inline void EndAppearancePreview(AppState& state) { AppearancePreview().Restore(state.settings); }
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
inline bool savePreviewOnce=false, previewSaveResult=false;
struct Observation {
    struct Item { std::string id; ImVec4 bounds, clip; bool disabled=false; float fontPixels=0; };
    struct Text { std::string id, text; ImVec4 bounds,clip; };
    int frame=0; bool open=false, prompt=false; int page=0; size_t pending=0;
    float draftVolume=0; bool draftRealtime=false; int draftTheme=0;
    ImVec4 bounds{};
    ImVec4 thesaurusTextColor{};
    std::vector<Item> items;
    std::vector<Text> texts;
};
inline Observation observation;
inline bool failSaveOnce=false;
inline void ObserveText(const char* id,const char* text,ImVec2 pos,ImVec4 clip,ImVec2 extent) {
    observation.texts.push_back({id,text,{pos.x,pos.y,pos.x+extent.x,pos.y+extent.y},clip});
}
inline void ObserveText(const char* id,const char* text,ImVec2 pos,ImVec4 clip,ImFont* font,float size) {
    ObserveText(id,text,pos,clip,font->CalcTextSizeA(size,FLT_MAX,0.f,text));
}
inline void ObserveWidget(const char* id) {
    const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
    const auto ca=ImGui::GetWindowDrawList()->GetClipRectMin(),cb=ImGui::GetWindowDrawList()->GetClipRectMax();
    observation.items.push_back({id,{a.x,a.y,b.x,b.y},{ca.x,ca.y,cb.x,cb.y},(ImGui::GetCurrentContext()->CurrentItemFlags&ImGuiItemFlags_Disabled)!=0,ImGui::GetFontSize()});
}
#else
inline void ObserveWidget(const char*) {}
inline void ObserveText(const char*,const char*,ImVec2,ImVec4,ImVec2) {}
inline void ObserveText(const char*,const char*,ImVec2,ImVec4,ImFont*,float) {}
#endif
inline void Observe(const char* id) {
    ObserveWidget(id);
#ifdef HARKEN_UI_CLIP_CHECK
    ui_clip::Item(id);
#endif
}
}
