// 设置读写：settings.ini 的解析、读入、保存，以及内置列视图预设。
// 函数体从 main.cpp 原样搬来；入口说明见 AppSettingsStore.h。

#include "AppSettingsStore.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "BetaFeatureFlags.h"
#include "BuildConfig.h"
#include "CenterSenseDsp.h"
#include "Database.h"
#include "DawTarget.h"
#include "DevToolsModule.h"
#include "DiagnosticsLogger.h"
#include "FeatureManifest.h"
#include "FileBrowser.h"
#include "FolderTreePathModePolicy.h"
#include "Localization.h"
#include "NamingScript.h"
#include "PathUtils.h"
#include "ProToolsBridge.h"
#include "ProductEdition.h"
#include "ProductModePresetDial.h"
#include "SettingsDialogState.h"
#include "SettingsFileWriter.h"
#include "SettingsMigration.h"
#include "SimilarityIndexer.h"
#include "SimilaritySearch.h"
#include "SpectrogramMath.h"
#include "ThemeEditor.h"
#include "ThemeSchedule.h"
#include "ThemeScheduleClock.h"
#include "TransferEngine.h"
#include "Utils.h"
#include "WaveformPresentationPolicy.h"
#include "WaveformSpectralColor.h"
#include "WindowsMain.h"
#include "WwiseTransferPersist.h"
#include "platform/filesystem.h"
#include "platform/system.h"
#include "platform/text_encoding.h"
#include "ui/UiScale.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

using harken::settings::ShouldOpenHarkenSearchGalleryFromEnv;

static std::string TrimLine(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

#ifdef _WIN32
static bool ParseBool(const std::string& v, bool defVal) {
    std::string s = v;
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    return defVal;
}

static int ParseInt(const std::string& v, int defVal) {
    try { return std::stoi(v); } catch (...) { return defVal; }
}

static float ParseFloat(const std::string& v, float defVal) {
    try { return std::stof(v); } catch (...) { return defVal; }
}
#endif

static std::string RepairUtf8AsAnsiMojibakeForSettings(const std::string& value) {
    std::string repaired = value;
    // The platform helper verifies the round-trip before accepting a change,
    // so trying it for every settings value is safe for valid UTF-8. A small
    // bounded loop also repairs names that were encoded through the legacy
    // path more than once.
    for (int pass = 0; pass < 3; ++pass) {
        const std::string next = Platform::TextEncoding::RepairUtf8MojibakeFromCp936(repaired);
        if (next.empty() || next == repaired) break;
        repaired = next;
    }
    return repaired;
}

// A truncated settings write can concatenate the next tab field onto a tab
// name (for example: "name?tab0_viewMode=1"). Keep the parser tolerant of
// that historical corruption without changing valid user-entered tab names.
static size_t FindEmbeddedTabSettingsKey(const std::string& value) {
    constexpr const char* kViewModeSuffix = "_viewMode=";
    size_t searchFrom = 0;
    while (true) {
        const size_t suffixPos = value.find(kViewModeSuffix, searchFrom);
        if (suffixPos == std::string::npos) return std::string::npos;

        size_t digitsBegin = suffixPos;
        while (digitsBegin > 0 &&
               std::isdigit(static_cast<unsigned char>(value[digitsBegin - 1]))) {
            --digitsBegin;
        }
        if (digitsBegin >= 3 && value.compare(digitsBegin - 3, 3, "tab") == 0) {
            return digitsBegin - 3;
        }
        searchFrom = suffixPos + 1;
    }
}

std::string SanitizeTabNameFromSettings(const std::string& rawValue) {
    std::string value = rawValue;
    const size_t embeddedKey = FindEmbeddedTabSettingsKey(value);
    if (embeddedKey != std::string::npos) {
        value.resize(embeddedKey);
        // A damaged line may leave a replacement/question marker directly
        // before the embedded key. It is a separator artifact, not a name.
        while (!value.empty() &&
               (value.back() == '?' || value.back() == '\r' || value.back() == '\n' ||
                value.back() == ' ' || value.back() == '\t')) {
            value.pop_back();
        }
    }
    value = RepairUtf8AsAnsiMojibakeForSettings(value);
    while (!value.empty() &&
           (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n')) {
        value.erase(value.begin());
    }
    while (!value.empty() &&
           (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) {
        value.pop_back();
    }
    const std::wstring wideValue = Platform::TextEncoding::Utf8ToWidePermissive(value);
    if (std::any_of(wideValue.begin(), wideValue.end(), [](wchar_t codePoint) {
            return codePoint >= 0xE000 && codePoint <= 0xF8FF;
        })) {
        // Private-use code points are the telltale result of the legacy tab
        // payload being decoded through the wrong code page. Let the caller
        // replace it with the localized default instead of exposing garbage.
        return {};
    }
    return value;
}

#ifdef _WIN32
static std::unordered_map<std::string, std::string> LoadKeyValueFile(const std::string& pathUtf8) {
    std::unordered_map<std::string, std::string> kv;
    std::string contents;
    if (!Platform::FileSystem::ReadFileText(pathUtf8, contents)) return kv;
    std::istringstream in(contents);
    std::string line;
    while (std::getline(in, line)) {
        line = TrimLine(line);
        if (line.empty()) continue;
        if (line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = TrimLine(line.substr(0, eq));
        std::string v = TrimLine(line.substr(eq + 1));
        if (!k.empty()) kv[k] = v;
    }
    return kv;
}
#endif

static bool SaveAppSettingsKeyValueFile(const std::string& pathUtf8, const std::vector<std::pair<std::string, std::string>>& items) {
    return harken::settings::SaveKeyValueFile(pathUtf8,items);
}

void PushRecentDbPath(AppState& state, const std::string& pathUtf8) {
    if (pathUtf8.empty()) return;
    const std::string canonicalPath = ResolveCanonicalHarkenSearchDatabasePathUtf8(pathUtf8);
    if (canonicalPath.empty()) return;
    auto& v = state.recentDbPathsUtf8;
    v.erase(std::remove(v.begin(), v.end(), canonicalPath), v.end());
    v.erase(std::remove_if(v.begin(), v.end(), [](const std::string& p) {
        return IsLegacyAuroOwnedDatabasePathUtf8(p);
    }), v.end());
    v.insert(v.begin(), canonicalPath);
    const size_t kMaxRecent = 10;
    if (v.size() > kMaxRecent) v.resize(kMaxRecent);
}

void LoadAudioSettingsEarly(AppState& state) {
    if (g_appSettingsPathUtf8.empty()) return;
    auto kv = LoadKeyValueFile(g_appSettingsPathUtf8);
    state.settings.audioOutputDeviceIndex = ParseInt(kv["audioOutputDeviceIndex"], -1);
    state.settings.audioOutputDeviceName = kv["audioOutputDeviceName"];
    state.settings.audioPeriodSizeMs = ParseInt(kv["audioPeriodSizeMs"], 10);
    if (state.settings.audioPeriodSizeMs < 5) state.settings.audioPeriodSizeMs = 5;
    if (state.settings.audioPeriodSizeMs > 100) state.settings.audioPeriodSizeMs = 100;
}

static constexpr int kCacheWaveformsOnScanSchema = 2;

static bool RemoveKeyValueFileEntry(const std::string& pathUtf8, const std::string& keyToRemove) {
    std::string contents;
    if (!Platform::FileSystem::ReadFileText(pathUtf8, contents)) return false;
    std::string filtered;
    filtered.reserve(contents.size());
    size_t cursor = 0;
    bool removed = false;
    while (cursor < contents.size()) {
        const size_t lineEnd = contents.find('\n', cursor);
        const size_t end = lineEnd == std::string::npos ? contents.size() : lineEnd + 1;
        const size_t contentEnd = lineEnd == std::string::npos ? end : lineEnd;
        std::string line = contents.substr(cursor, contentEnd - cursor);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        const std::string key = eq == std::string::npos ? std::string() : TrimLine(line.substr(0, eq));
        if (key == keyToRemove) removed = true;
        else filtered.append(contents, cursor, end - cursor);
        cursor = end;
    }
    if (!removed) return true;
    Platform::FileSystem::StreamWriter writer;
    if (!writer.Open(pathUtf8, false, true)) return false;
    return writer.Write(filtered);
}

// SECTION 3 - App Settings IO

// Shared by the panels Harken has and the ones plugins bring along.
void LoadPanelState(std::unordered_map<std::string, std::string>& kv, const std::string& prefix, PanelState& p) {
    p.visible = ParseBool(kv[prefix + "_visible"], p.visible);
    p.floating = ParseBool(kv[prefix + "_floating"], p.floating);
    p.dockedWidth = ParseFloat(kv[prefix + "_dockedWidth"], p.dockedWidth);
    p.dockedHeight = ParseFloat(kv[prefix + "_dockedHeight"], p.dockedHeight);
    p.floatX = ParseFloat(kv[prefix + "_floatX"], p.floatX);
    p.floatY = ParseFloat(kv[prefix + "_floatY"], p.floatY);
    p.floatW = ParseFloat(kv[prefix + "_floatW"], p.floatW);
    p.floatH = ParseFloat(kv[prefix + "_floatH"], p.floatH);
    p.dockSide = (DockSide)ParseInt(kv[prefix + "_dockSide"], (int)p.dockSide);
    p.monitorId = kv[prefix + "_monitorId"];
    const auto monitorRelX = kv.find(prefix + "_monitorRelX");
    const auto monitorRelY = kv.find(prefix + "_monitorRelY");
    if (monitorRelX != kv.end() && monitorRelY != kv.end()) {
        p.monitorRelX = ParseFloat(monitorRelX->second, 0.0f);
        p.monitorRelY = ParseFloat(monitorRelY->second, 0.0f);
        p.hasMonitorRelative = true;
    }
    p.restoreClampPending = true;
}

std::string PluginPanelKey(const PluginPanel& panel) {
    return "plugin." + panel.module.substr(std::strlen("mod-plugin-")) + ".panel";
}

PluginPanel* FindPluginPanel(AppState& state, std::string_view module) {
    for (auto& panel : state.pluginPanels)
        if (panel.module == module) return &panel;
    return nullptr;
}

void LoadAppSettings(AppState& state) {
    // Seed the built-in dial presets before either first-launch early return.
    // A clean open-source profile must show the preset switcher without
    // waiting for a settings file to be created.
    if (state.columnPresets.empty()) InitDefaultColumnPresets(state);
    state.settings.siliconFlowApiKey.clear();
    (void)DeleteSiliconFlowApiKey();
    if (g_appSettingsPathUtf8.empty()) return;
    auto kv = LoadKeyValueFile(g_appSettingsPathUtf8);
    (void)RemoveKeyValueFileEntry(g_appSettingsPathUtf8, "siliconFlowApiKey");
    (void)RemoveKeyValueFileEntry(g_appSettingsPathUtf8, "siliconFlowApiKeyPendingClear");
#ifdef __APPLE__
    const auto preventDiskIdle = kv.find("preventDiskIdleWhileOpen");
    state.settings.preventDiskIdleWhileOpen = preventDiskIdle != kv.end() && ParseBool(preventDiskIdle->second, false);
    Platform::SetDiskIdlePrevention(state.settings.preventDiskIdleWhileOpen);
#endif
    if (kv.empty()) return;
    state.similarSoundsDeep = ParseBool(kv["similarDeep"], false);
    state.similarSoundsPreset = static_cast<SimilarityPreset>(std::clamp(ParseInt(kv["similarPreset"], 0), 0, 4));

    // Panel states (new unified system)
    auto loadPanel = [&](const std::string& prefix, AppState::PanelState& p) { LoadPanelState(kv, prefix, p); };
    state.settings.pluginValues.clear();
    for (const auto& [key, value] : kv)
        if (key.compare(0, 7, "plugin.") == 0 || key.compare(0, 8, "plugins.") == 0) state.settings.pluginValues[key] = value;
    // Loopback was built in before it became a plugin; what was chosen back then still counts.
    for (const auto& [before, now] : {std::pair{"loopbackSeconds", "mode"}, {"loopbackEndpoint", "source"},
                                      {"loopbackDisplay", "display"}, {"loopbackLibraryPath", "folder"}})
        if (const auto value = kv.find(before); value != kv.end())
            state.settings.pluginValues.emplace(std::string("plugin.harken.loopback.") + now, value->second);
    loadPanel("panelSidebar", state.panelSidebar);
    loadPanel("panelFileInfo", state.panelFileInfo);
    loadPanel("panelWaveform", state.panelWaveform);
    loadPanel("panelDatabase", state.panelDatabase);
    loadPanel("panelUCSBrowser", state.panelUCSBrowser);
    loadPanel("panelTagBrowser", state.panelTagBrowser);
    loadPanel("panelWorkflow", state.panelWorkflow);
    loadPanel("panelTransfer", state.panelTransfer);
    loadPanel("panelBatchEdit", state.panelBatchEdit);
    loadPanel("panelClipTracks", state.panelClipTracks);
    state.dockTabGroups.Load(kv["dockTabGroups"]);
    if (state.dockTabGroups.Find("similar-sounds"))
        loadPanel("panelDockSimilar", state.panelSimilarSounds);

// Legacy panels (for backward compatibility).
    state.fileInfoDetached = ParseBool(kv["fileInfoDetached"], state.fileInfoDetached);
    state.folderBrowserDetached = ParseBool(kv["folderBrowserDetached"], state.folderBrowserDetached);
    state.fileInfoDockSide = (DockSide)ParseInt(kv["fileInfoDockSide"], (int)state.fileInfoDockSide);
    state.sidebarDockSide = (DockSide)ParseInt(kv["sidebarDockSide"], (int)state.sidebarDockSide);

    // Before the Dock tree consumed this field, Info was rendered on the right
    // while the unified panel state could still save its generic Left default.
    // Repair that inconsistent legacy record once, then honor future choices.
    if (ParseInt(kv["infoPanelLayoutVersion"], 0) < 1) {
        if (!state.panelFileInfo.floating &&
            state.panelFileInfo.dockSide == DockSide::Left &&
            state.fileInfoDockSide == DockSide::Right) {
            state.panelFileInfo.dockSide = DockSide::Right;
        }
        state.settingsDirty = true;
    }

    state.settings.infoPages.visibleMask = ParseInt(kv["infoPageVisibleMask"], 15);
    state.settings.infoPages.selected = ParseInt(kv["infoSelectedPage"], 1);
    state.settings.infoPages.similarSoundsVisible = ParseBool(kv["infoShowSimilarSounds"], true);
    state.settings.infoPages.Normalize(AURA_BUILD_DIAGNOSTICS != 0);

    // UI sizing. Reading font is the single user-facing size; chrome is pinned.
    {
        auto itReading = kv.find("readingFontSize");
        auto itList    = kv.find("listFontSize");
        auto itFont    = kv.find("fontSize");
        state.settings.readingFontSize = ResolveReadingFontSize(
            itReading != kv.end(), itReading != kv.end() ? ParseInt(itReading->second, kDefaultReadingFontPx) : kDefaultReadingFontPx,
            itList    != kv.end(), itList    != kv.end() ? ParseInt(itList->second, kDefaultReadingFontPx) : kDefaultReadingFontPx,
            itFont    != kv.end(), itFont    != kv.end() ? ParseInt(itFont->second, kDefaultReadingFontPx) : kDefaultReadingFontPx,
            kDefaultReadingFontPx);
        // Chrome is fixed at kChromeFontPx.
        state.settings.fontSize = kChromeFontPx;
        state.settings.uiScalePercent = aura::ui::dpi::ResolveInterfaceScalePercent(
            ParseInt(kv["uiScalePercent"], 100));
        // List font is independently adjustable and keeps its own default.
        state.settings.listFontSize = itList != kv.end()
            ? std::clamp(ParseInt(itList->second, kDefaultListFontPx), 10, kMaxListFontPx)
            : kDefaultListFontPx;
        state.settings.uiFontFamilies = {
            kv["chineseFontFamily"] == UiFontFamilies::SourceHanSans,
            kv["englishFontFamily"] == UiFontFamilies::Inter,
            kv["numeralFontFamily"] == UiFontFamilies::JetBrainsMono
        };
    }
    state.settings.rowHeight = ParseInt(kv["rowHeight"], state.settings.rowHeight);
    state.settings.listDensity = static_cast<ListDensity>(ParseInt(kv["listDensity"], (int)state.settings.listDensity));
    state.settings.rowHeight = state.settings.getEffectiveRowHeight(); // legacy density or explicit custom height
#ifdef __APPLE__
    constexpr float settingsDialogMinWidth = AppSettings::kMacSettingsDialogMinWidth;
#else
    constexpr float settingsDialogMinWidth = 820.0f;
#endif
    state.settings.settingsDialogWidth = std::clamp(
        ParseFloat(kv["settingsDialogWidth"], state.settings.settingsDialogWidth),
        settingsDialogMinWidth, 1600.0f);
    state.settings.settingsDialogHeight = std::clamp(
        ParseFloat(kv["settingsDialogHeight"], state.settings.settingsDialogHeight),
        520.0f, 1200.0f);
    state.settings.waveformPanelHeight = ParseFloat(kv["waveformPanelHeight"], state.settings.waveformPanelHeight);
    state.settings.sidebarRelatedPathsHeight = std::clamp(
        ParseFloat(kv["sidebarRelatedPathsHeight"], state.settings.sidebarRelatedPathsHeight),
        72.0f,
        420.0f);
    state.settings.meterWidth = std::clamp(
        ParseFloat(kv["meterWidth"], state.settings.meterWidth),
        40.0f, 300.0f);
    {
        int layoutInt = ParseInt(kv["meterChannelLayout"], (int)state.settings.meterChannelLayout);
        if (layoutInt < 0 || layoutInt > (int)MeterChannelLayout::Numeric) layoutInt = 0;
        state.settings.meterChannelLayout = (MeterChannelLayout)layoutInt;
    }
    // [已移除 WebUI]
    state.settings.theme = (AppTheme)ParseInt(kv["theme"], (int)state.settings.theme);
    state.settings.themeScheduleMode = harken::theme_schedule::ModeFromSetting(
        ParseInt(kv["themeScheduleMode"], (int)state.settings.themeScheduleMode));
    state.settings.language = (AppLanguage)ParseInt(kv["language"], (int)state.settings.language);
    g_currentLanguage = state.settings.language;  // Apply language immediately
    {
        auto itCustomThemeName = kv.find("customThemeName");
        if (itCustomThemeName != kv.end()) {
            state.settings.customThemeName = itCustomThemeName->second;
        }
    }

    // Custom colors
    state.settings.useCustomColors = ParseBool(kv["useCustomColors"], state.settings.useCustomColors);
    state.settings.customAccentColor.x = ParseFloat(kv["customAccentR"], state.settings.customAccentColor.x);
    state.settings.customAccentColor.y = ParseFloat(kv["customAccentG"], state.settings.customAccentColor.y);
    state.settings.customAccentColor.z = ParseFloat(kv["customAccentB"], state.settings.customAccentColor.z);
    state.settings.customWaveformColor.x = ParseFloat(kv["customWaveformR"], state.settings.customWaveformColor.x);
    state.settings.customWaveformColor.y = ParseFloat(kv["customWaveformG"], state.settings.customWaveformColor.y);
    state.settings.customWaveformColor.z = ParseFloat(kv["customWaveformB"], state.settings.customWaveformColor.z);
    state.settings.customVolumeColor.x = ParseFloat(kv["customVolumeR"], state.settings.customVolumeColor.x);
    state.settings.customVolumeColor.y = ParseFloat(kv["customVolumeG"], state.settings.customVolumeColor.y);
    state.settings.customVolumeColor.z = ParseFloat(kv["customVolumeB"], state.settings.customVolumeColor.z);
    state.settings.customTextColor.x = ParseFloat(kv["customTextR"], state.settings.customTextColor.x);
    state.settings.customTextColor.y = ParseFloat(kv["customTextG"], state.settings.customTextColor.y);
    state.settings.customTextColor.z = ParseFloat(kv["customTextB"], state.settings.customTextColor.z);
    state.settings.customBgColor.x = ParseFloat(kv["customBgR"], state.settings.customBgColor.x);
    state.settings.customBgColor.y = ParseFloat(kv["customBgG"], state.settings.customBgColor.y);
    state.settings.customBgColor.z = ParseFloat(kv["customBgB"], state.settings.customBgColor.z);

    // View/filter
    {
        const int savedViewMode = ParseInt(kv["viewMode"], (int)state.viewMode);
        state.viewMode = MapLegacyViewMode(savedViewMode);
        if (savedViewMode == 2) {
            state.viewMode = ViewMode::Database; // former Favorites
        }
    }
    {
        const int savedBrowserScope = ParseInt(kv["browserScope"], (int)state.fileBrowser.getScope());
        state.fileBrowser.setScope(savedBrowserScope == (int)BrowserScope::RecursiveAudio
            ? BrowserScope::RecursiveAudio
            : BrowserScope::CurrentDir);
    }
    state.settings.coverWallIntegratedMode = ParseBool(
        kv["coverWallIntegratedMode"],
        HarkenSearch::BetaFeatureFlags::kEnableReplacementCoverWallIntegratedModeByDefault);
    state.folderFilterActive = ParseBool(kv["folderFilterActive"], state.folderFilterActive);
    auto itFolder = kv.find("selectedFolderPath");
    // T2.6: 反序列化注入必须 canonical (T1.0 v2 §5 契约 4)
    if (itFolder != kv.end()) state.selectedFolderPath = HarkenSearch::CanonicalFolderPath(itFolder->second);

    // Product mode (F-033)
    state.settings.productMode = (ProductMode)ParseInt(kv["productMode"], (int)state.settings.productMode);
    if (state.settings.productMode == ProductMode::Music && !CanUseMusicMode()) {
        state.settings.productMode = ProductMode::SFX;
    }

    // Playback/UI behavior
    state.settings.playbackMode = (PlaybackMode)ParseInt(kv["playbackMode"], (int)state.settings.playbackMode);
    state.settings.autoplayOnSelect = ParseBool(kv["autoplayOnSelect"], state.settings.autoplayOnSelect);
    state.settings.autoplayFolderOnClick = ParseBool(kv["autoplayFolderOnClick"], state.settings.autoplayFolderOnClick);
    state.settings.showMilliseconds = ParseBool(kv["showMilliseconds"], state.settings.showMilliseconds);
    state.settings.showFrameNumber = ParseBool(kv["showFrameNumber"], state.settings.showFrameNumber);
    state.settings.hideWindowOnDrag = ParseBool(kv["hideWindowOnDrag"], state.settings.hideWindowOnDrag);
    g_hideWindowOnDrag = state.settings.hideWindowOnDrag;  // Sync global
    state.settings.pausePlaybackOnDragStart = ParseBool(kv["pausePlaybackOnDragStart"], state.settings.pausePlaybackOnDragStart);
    {
        const int rawMode = ParseInt(kv["folderTreePathMode"], static_cast<int>(state.settings.folderTreePathMode));
        state.settings.folderTreePathMode = (rawMode == 1)
            ? aura::folder_tree::PathMode::Pilot
            : aura::folder_tree::PathMode::Absolute;
    }
    state.settings.hideWindowOnDragDelayMs = ParseInt(kv["hideWindowOnDragDelayMs"], state.settings.hideWindowOnDragDelayMs);
    if (state.settings.hideWindowOnDragDelayMs < 100) state.settings.hideWindowOnDragDelayMs = 100;
    if (state.settings.hideWindowOnDragDelayMs > 2000) state.settings.hideWindowOnDragDelayMs = 2000;
    g_hideWindowOnDragDelayMs = (UINT)state.settings.hideWindowOnDragDelayMs;
    state.settings.showFileExtension = ParseBool(kv["showFileExtension"], state.settings.showFileExtension);
    state.settings.tabRandomColor = ParseBool(kv["tabRandomColor"], state.settings.tabRandomColor);
    state.settings.showGuidedMode = ParseBool(kv["showGuidedMode"], state.settings.showGuidedMode);
    if (const auto* savedSuffix = PreferredOutputSuffixSetting(kv)) {
        state.settings.keepHarkenSearchOutputProcessingSuffix = ParseBool(
            *savedSuffix, state.settings.keepHarkenSearchOutputProcessingSuffix);
        if (kv.find("keepHarkenSearchOutputProcessingSuffix") == kv.end()) {
            state.settingsDirty = true; // Save once under the current key.
        }
    }
    state.settings.waveformDisplayMode = std::clamp(ParseInt(kv["waveformDisplayMode"], state.settings.waveformDisplayMode),0,2);
    state.settings.waveformStyle = NormalizeMainWaveformConfiguredStyle(
        ParseInt(kv["waveformStyle"], state.settings.waveformStyle));
    state.settings.miniWaveformRmsBodyStyle = ParseBool(
        kv["miniWaveformRmsBodyStyle"],
        state.settings.miniWaveformRmsBodyStyle);
    g_miniWaveformRmsBodyStyle = state.settings.miniWaveformRmsBodyStyle;
    state.settings.showLoudnessMeter = kEnableLufsUiAndDetection
        ? ParseBool(kv["showLoudnessMeter"], state.settings.showLoudnessMeter)
        : false;
    state.settings.showRMSMeter = ParseBool(kv["showRMSMeter"], state.settings.showRMSMeter);
    state.settings.showTruePeakMeter = ParseBool(kv["showTruePeakMeter"], state.settings.showTruePeakMeter);
    state.settings.defaultFrameRate = ParseFloat(kv["defaultFrameRate"], state.settings.defaultFrameRate);
    state.settings.randomSampleSize = ParseInt(kv["randomSampleSize"], state.settings.randomSampleSize);
    state.settings.autoCacheWaveforms = ParseBool(kv["autoCacheWaveforms"], state.settings.autoCacheWaveforms);
    state.settings.idleAssetBackfillEnabled = ParseBool(
        kv["idleAssetBackfillEnabled"], state.settings.idleAssetBackfillEnabled);
    state.settings.idleAssetBackfillDelayMinutes = ParseInt(
        kv["idleAssetBackfillDelayMinutes"], state.settings.idleAssetBackfillDelayMinutes);
    state.settings.idleAssetBackfillDelayMinutes =
        std::clamp(state.settings.idleAssetBackfillDelayMinutes, 1, 240);
    const int cacheWaveformsOnScanSchema = ParseInt(kv["cacheWaveformsOnScanSchema"], 0);
    if (cacheWaveformsOnScanSchema >= kCacheWaveformsOnScanSchema) {
        state.settings.cacheWaveformsOnScan = ParseBool(kv["cacheWaveformsOnScan"], state.settings.cacheWaveformsOnScan);
    } else {
        state.settings.cacheWaveformsOnScan = false;
    }
    state.settings.continuousPlayback = ParseBool(kv["continuousPlayback"], state.settings.continuousPlayback);
    state.settings.shufflePlayback = ParseBool(kv["shufflePlayback"], state.settings.shufflePlayback);

    // ListeningMode: if key exists use it, otherwise derive from legacy bools
    {
        auto itLM = kv.find("listeningMode");
        if (itLM != kv.end()) {
            state.settings.listeningMode = static_cast<ListeningMode>(ParseInt(itLM->second, (int)state.settings.listeningMode));
            state.settings.syncFromListeningMode();
        } else {
            state.settings.deriveListeningModeFromBools();
        }
    }
    state.settings.playerSelectionLink = ParseBool(kv["playerSelectionLink"], state.settings.playerSelectionLink);
    state.settings.showMascot = ParseBool(kv["showMascot"], state.settings.showMascot);
    state.settings.showClickRipple = ParseBool(kv["showClickRipple"], state.settings.showClickRipple);

    // Read sidebar module visibility.
    state.settings.showViewMode = ParseBool(kv["showViewMode"], state.settings.showViewMode);
    state.settings.showFolderTree = ParseBool(kv["showFolderTree"], state.settings.showFolderTree);
    state.settings.showRelatedPaths = ParseBool(kv["showRelatedPaths"], state.settings.showRelatedPaths);
    state.settings.showMetadataFilter = ParseBool(kv["showMetadataFilter"], state.settings.showMetadataFilter);
    state.settings.showPlaylists = ParseBool(kv["showPlaylists"], state.settings.showPlaylists);
    state.settings.showPlaylistQuickBar = ParseBool(kv["showPlaylistQuickBar"], state.settings.showPlaylistQuickBar);
    state.settings.playlistQuickBarOrder.clear();
    {
        auto itOrder = kv.find("playlistQuickBarOrder");
        if (itOrder != kv.end()) {
            const std::string& s = itOrder->second;
            size_t p = 0;
            while (p < s.size()) {
                size_t c = s.find(',', p);
                std::string tok = s.substr(p, c == std::string::npos ? std::string::npos : c - p);
                try {
                    int64_t id = std::stoll(tok);
                    if (id > 0 && std::find(state.settings.playlistQuickBarOrder.begin(),
                                            state.settings.playlistQuickBarOrder.end(),
                                            id) == state.settings.playlistQuickBarOrder.end()) {
                        state.settings.playlistQuickBarOrder.push_back(id);
                    }
                } catch (...) {
                }
                if (c == std::string::npos) break;
                p = c + 1;
            }
        }
    }
    state.settings.playlistQuickBarHiddenIds.clear();
    {
        auto itHidden = kv.find("playlistQuickBarHiddenIds");
        if (itHidden != kv.end()) {
            const std::string& s = itHidden->second;
            size_t p = 0;
            while (p < s.size()) {
                size_t c = s.find(',', p);
                std::string tok = s.substr(p, c == std::string::npos ? std::string::npos : c - p);
                try {
                    int64_t id = std::stoll(tok);
                    if (id > 0 && std::find(state.settings.playlistQuickBarHiddenIds.begin(),
                                            state.settings.playlistQuickBarHiddenIds.end(),
                                            id) == state.settings.playlistQuickBarHiddenIds.end()) {
                        state.settings.playlistQuickBarHiddenIds.push_back(id);
                    }
                } catch (...) {
                }
                if (c == std::string::npos) break;
                p = c + 1;
            }
        }
    }
    state.settings.showTagCloud = ParseBool(kv["showTagCloud"], state.settings.showTagCloud);
    state.settings.showFolderShortcuts = ParseBool(kv["showFolderShortcuts"], state.settings.showFolderShortcuts);

    // Read sidebar section, size, and ordering state.
    state.settings.activeSidebarSection = ParseInt(kv["activeSidebarSection"], state.settings.activeSidebarSection);
    state.settings.sidebarSize = (AppSettings::SidebarSize)std::clamp(
        ParseInt(kv["sidebarSize"], (int)state.settings.sidebarSize), 0, 2);
    {
        // sidebarSectionOrder is stored as CSV "a,b,c,d,e,f"; must be a valid permutation of 0..5.
        auto itOrd = kv.find("sidebarSectionOrder");
        if (itOrd != kv.end()) {
            int parsed[AppSettings::kSidebarSectionCount] = {};
            int n = 0;
            const std::string& s = itOrd->second;
            size_t p = 0;
            bool parseOk = true;
            while (p < s.size() && n < AppSettings::kSidebarSectionCount) {
                size_t c = s.find(',', p);
                std::string tok = s.substr(p, c == std::string::npos ? std::string::npos : c - p);
                try { parsed[n++] = std::stoi(tok); }
                catch (...) { parseOk = false; break; }
                if (c == std::string::npos) break;
                p = c + 1;
            }
            bool ok = parseOk && (n == AppSettings::kSidebarSectionCount);
            if (ok) {
                bool seen[AppSettings::kSidebarSectionCount] = {};
                for (int i = 0; i < AppSettings::kSidebarSectionCount; i++) {
                    if (parsed[i] < 0 || parsed[i] >= AppSettings::kSidebarSectionCount || seen[parsed[i]]) {
                        ok = false; break;
                    }
                    seen[parsed[i]] = true;
                }
            }
            if (ok) {
                for (int i = 0; i < AppSettings::kSidebarSectionCount; i++)
                    state.settings.sidebarSectionOrder[i] = parsed[i];
            }
            // else: keep defaults
        }
    }

    // Diagnostics mode
    state.settings.diagnosticMode = ParseBool(kv["diagnosticMode"], state.settings.diagnosticMode);
    state.settings.showDiagnosticOverlay = ParseBool(kv["showDiagnosticOverlay"], state.settings.showDiagnosticOverlay);
    state.settings.showGMPanel = ParseBool(kv["showGMPanel"], state.settings.showGMPanel);
    {
        auto it = kv.find("diagnosticListenCategory");
        if (it != kv.end()) state.settings.diagnosticListenCategory = it->second;
    }

    // License / Trial state
    {
        auto itKey = kv.find("licenseKey");
        if (itKey != kv.end()) state.licenseState.licenseKey = itKey->second;
        state.licenseState.trialStartTime = (int64_t)ParseFloat(kv["trialStartTime"], (float)state.licenseState.trialStartTime);
        state.licenseState.trialDays = ParseInt(kv["trialDays"], state.licenseState.trialDays);
        state.licenseState.activationTime = (int64_t)ParseFloat(kv["licenseActivationTime"], (float)state.licenseState.activationTime);
        ProductEdition::initializeLicense(state.licenseState);
        ProductEdition::setLicenseState(&state.licenseState);
        // Load feature manifest for packaging-level feature gating
        FeatureManifest::loadAndVerify(GetExeDirUtf8());
    }

    // 加载性能参数
    state.settings.memoryProfile = ParseInt(kv["memoryProfile"], state.settings.memoryProfile);
    state.settings.fpsLimit = ParseInt(kv["fpsLimit"], state.settings.fpsLimit);
    state.settings.thumbnailMaxResolution = ParseInt(kv["thumbnailMaxResolution"], state.settings.thumbnailMaxResolution);
    state.settings.threadLimit = ParseInt(kv["threadLimit"], state.settings.threadLimit);
    state.settings.similarityAnalysisConcurrency = std::clamp(
        ParseInt(kv["similarityAnalysisConcurrency"], state.settings.similarityAnalysisConcurrency),
        1, HarkenSearch::kMaxSimilarityConcurrency);
    // 相似分析「分析结果」弹窗尺寸：非法或缺失时回到默认 1180x780
    state.settings.similarAnalysisReportWidth = ParseFloat(kv["similarAnalysisReportWidth"],
        state.settings.similarAnalysisReportWidth);
    state.settings.similarAnalysisReportHeight = ParseFloat(kv["similarAnalysisReportHeight"],
        state.settings.similarAnalysisReportHeight);

    // Send-to-DAW targets
    state.settings.reaperSetupNoticeDismissed = ParseInt(kv["reaperSetupNoticeDismissed"], 0) != 0;
    state.selectedDAWIndex = ParseInt(kv["selectedDAWIndex"], 0);
    {
        int dawCount = ParseInt(kv["dawTargetCount"], 0);
        state.settings.dawTargets.clear();
        for (int i = 0; i < dawCount && i < 9; ++i) {
            std::string prefix = "dawTarget" + std::to_string(i) + "_";
            DawTarget dt;
            dt.name = kv[prefix + "name"];
            dt.exePath = kv[prefix + "exePath"];
            dt.processName = kv[prefix + "processName"];
            // Backward compat: old sendMethod (0=launch,1=clipboard) maps to new DawSendMode
            int modeVal = ParseInt(kv[prefix + "mode"], ParseInt(kv[prefix + "sendMethod"], 0));
            if (modeVal == 0 && kv.count(prefix + "mode") == 0 && kv.count(prefix + "sendMethod")) {
                // Old format: sendMethod=0 was "launch", =1 was "clipboard"
                int old = ParseInt(kv[prefix + "sendMethod"], 0);
                modeVal = (old == 1) ? 0 : 1;  // old 1→Clipboard(0), old 0→LaunchExe(1)
            }
            dt.mode = static_cast<DawSendMode>(std::clamp(modeVal, 0, 3));
            dt.httpPort = ParseInt(kv[prefix + "httpPort"], 8080);
            dt.enabled = ParseInt(kv[prefix + "enabled"], 1) != 0;
            dt.fallbackToClipboard = ParseInt(kv[prefix + "fallback"], 1) != 0;
            dt.autoDetect = ParseInt(kv[prefix + "autoDetect"], 1) != 0;
            // S9: Pro Tools spot mode and track fallback
            if (kv.count(prefix + "ptSpotMode"))
                dt.ptSpotMode = HarkenSearch::ProTools::SpotModeFromKey(kv[prefix + "ptSpotMode"]);
            if (kv.count(prefix + "ptTrackFallback"))
                dt.ptTrackFallback = HarkenSearch::ProTools::TrackFallbackFromKey(kv[prefix + "ptTrackFallback"]);
            if (!dt.name.empty()) state.settings.dawTargets.push_back(std::move(dt));
        }
    }
    // Seed default DAW presets if none configured or all are placeholders
    {
        bool needDefaults = state.settings.dawTargets.empty();
        if (!needDefaults) {
            // Check if all entries are auto-generated placeholders (no processName)
            bool allPlaceholder = true;
            for (auto& dt : state.settings.dawTargets) {
                if (!dt.processName.empty()) { allPlaceholder = false; break; }
            }
            needDefaults = allPlaceholder;
        }
        if (needDefaults) {
            state.settings.dawTargets.clear();
            auto add = [&](const char* name, const char* proc, DawSendMode m) {
                DawTarget dt;
                dt.name = name;
                dt.processName = proc;
                dt.mode = m;
                state.settings.dawTargets.push_back(std::move(dt));
            };
            add("REAPER",            "reaper.exe",      DawSendMode::NamedPipe);
#ifndef __APPLE__
            add("Pro Tools",         "ProTools.exe",     DawSendMode::LaunchExe);
            add("Cubase",            "Cubase14.exe",     DawSendMode::LaunchExe);
            add("Nuendo",            "Nuendo.exe",       DawSendMode::LaunchExe);
#endif
            state.selectedDAWIndex = 0;
        }
    }

#if !AURA_INTERNAL_BETA
    // dev_mode.txt enables diagnostics and the overlay at startup.
    // 内测版构建下完全不检测 dev_mode.txt、不自动开诊断 UI（aura_diagnostics_live.jsonl
    // Support diagnostics remain controlled by AURA_BUILD_DIAGNOSTICS.
    {
        std::string exeDirUtf8 = GetExeDirUtf8();
        bool isDevMode = PathExistsUtf8(exeDirUtf8 + "\\dev_mode.txt");
        if (isDevMode) {
            // 开发模式下强制启用诊断功能
            if (!state.settings.diagnosticMode) {
                state.settings.diagnosticMode = true;
                DevTools_SetEnabled(true);
            }
            // 开发模式下，如果诊断模式已启用，自动显示悬浮窗
            if (state.settings.diagnosticMode && !ShouldOpenHarkenSearchGalleryFromEnv()) {
                state.settings.showDiagnosticOverlay = true;
            }
        }
    }
#endif
#if AURA_BUILD_DIAGNOSTICS
    DiagnosticsLogger::instance().setCategoryFilter(state.settings.diagnosticListenCategory);
#endif

    // 音频设置（输出设备、缓冲周期）
    state.settings.audioOutputDeviceIndex = ParseInt(kv["audioOutputDeviceIndex"], state.settings.audioOutputDeviceIndex);
    state.settings.audioOutputDeviceName = kv["audioOutputDeviceName"];
    state.settings.audioPeriodSizeMs = ParseInt(kv["audioPeriodSizeMs"], state.settings.audioPeriodSizeMs);
    if (state.settings.audioPeriodSizeMs < 5) state.settings.audioPeriodSizeMs = 5;
    if (state.settings.audioPeriodSizeMs > 100) state.settings.audioPeriodSizeMs = 100;

    // Transport visibility defaults to the old all-visible behavior.
    auto& transportVisibility = state.settings.transportEffectVisibility;
    transportVisibility.mono = ParseBool(kv["showTransportMono"], true);
    transportVisibility.reverse = ParseBool(kv["showTransportReverse"], true);
    transportVisibility.pan = ParseBool(kv["showTransportPan"], true);
    transportVisibility.soundstage = ParseBool(kv["showTransportSoundstage"], true);
    transportVisibility.eq = ParseBool(kv["showTransportEQ"], true);
    if (!transportVisibility.reverse && state.audioEngine.isReversed()) {
        // Importing settings into an active player must bypass reverse now.
        // Keep the selected source interval aligned with the forward timeline.
        const float in=state.audioEngine.getInPoint(), out=state.audioEngine.getOutPoint();
        if (state.audioEngine.setReverse(false) &&
            (in>0.0f || out<1.0f) && in<out) {
            state.audioEngine.clearInOutPoints();
            state.audioEngine.setInPoint(1.0f-out);
            state.audioEngine.setOutPoint(1.0f-in);
        }
    }
    state.audioEngine.setTransportEffectVisibility(transportVisibility);

    // Audio mode and volume. Hidden mono retains its requested setting while
    // playback uses stereo; the next show restores that setting.
    state.hiddenMonoRestore = ParseBool(kv["monoMode"], state.audioEngine.isMono());
    state.audioEngine.setMono(transportVisibility.mono && state.hiddenMonoRestore);
    state.hiddenReverseRestore = ParseBool(kv["reverseVisibilityRestore"], false);
    state.pendingReverseRestore = transportVisibility.reverse && state.hiddenReverseRestore;
    float volume = ParseFloat(kv["volume"], 1.0f);
    state.audioEngine.setVolume(volume);
    float pan = ParseFloat(kv["pan"], 0.0f);
    state.audioEngine.setPan(pan);
    float centerSense = ParseFloat(kv["centerSense"], 0.0f);
    state.audioEngine.setCenterSense(centerSense);
    MagicEQSettings magicEQ = state.audioEngine.getMagicEQ();
    magicEQ.enabled = ParseBool(kv["magicEqEnabled"], magicEQ.enabled);
    magicEQ.mode = kv["magicEqMode"] == "notch" ? MagicEQMode::Notch : MagicEQMode::Pass;
    magicEQ.steepness = kv["magicEqSteepness"] == "soft" ? CenterSenseDsp::MagicEQSteepness::Soft
        : kv["magicEqSteepness"] == "very-steep" ? CenterSenseDsp::MagicEQSteepness::VerySteep
        : kv["magicEqSteepness"] == "brickwall" ? CenterSenseDsp::MagicEQSteepness::Brickwall
        : CenterSenseDsp::MagicEQSteepness::Steep;
    magicEQ.centerFreq = ParseFloat(kv["magicEqCenterFreq"], magicEQ.centerFreq);
    // A new installation starts with roughly 40% of the logarithmic rail selected.
    // An existing saved selection always wins.
    magicEQ.halfWidthPercent = ParseFloat(kv["magicEqHalfWidthPercent"], 20.0f);
    magicEQ.widgetWidth = ParseFloat(kv["magicEqWidgetWidth"], magicEQ.widgetWidth);
    state.audioEngine.setMagicEQ(magicEQ);
    float bassMonoFreq = ParseFloat(kv["bassMonoFreq"], 0.0f);
    state.audioEngine.setBassMonoFreq(bassMonoFreq);
    // Channel solo is a transient audition state, not a startup preference.
    // Do not restore it from settings; otherwise Aris can launch with L/R
    // visually active before the user explicitly solos a channel in this session.
    state.audioEngine.setChannelSolo(0);

    // Click protection (fade in/out)
    state.settings.fadeInOutEnabled = ParseBool(kv["fadeInOutEnabled"], state.settings.fadeInOutEnabled);
    state.settings.fadeInOutMs = ParseInt(kv["fadeInOutMs"], state.settings.fadeInOutMs);
    if (state.settings.fadeInOutMs < 0) state.settings.fadeInOutMs = 0;
    if (state.settings.fadeInOutMs > 60) state.settings.fadeInOutMs = 60;
    state.audioEngine.setFadeInOutEnabled(state.settings.fadeInOutEnabled);
    state.audioEngine.setFadeInOutMs(state.settings.fadeInOutMs);

    if (state.settings.audioOutputDeviceIndex >= -1) {
        int resolvedOutputDeviceIndex = state.settings.audioOutputDeviceIndex;
        if (resolvedOutputDeviceIndex >= 0) {
            const std::vector<OutputDeviceInfo> devices = state.audioEngine.enumerateOutputDevices();
            const std::string savedOutputDeviceName = state.settings.audioOutputDeviceName;
            bool verifiedPersistedDevice = false;
            if (!savedOutputDeviceName.empty()) {
                if (resolvedOutputDeviceIndex < (int)devices.size() &&
                    devices[(size_t)resolvedOutputDeviceIndex].name == savedOutputDeviceName) {
                    verifiedPersistedDevice = true;
                } else {
                    for (int i = 0; i < (int)devices.size(); ++i) {
                        if (devices[(size_t)i].name == savedOutputDeviceName) {
                            resolvedOutputDeviceIndex = i;
                            verifiedPersistedDevice = true;
                            break;
                        }
                    }
                }
            }
            if (!verifiedPersistedDevice) {
#if AURA_BUILD_DIAGNOSTICS
                DIAG_SYSTEM_FMT("Audio", "OutputDeviceIndexResetToDefault: legacyOrStaleIndex=%d savedName=%s deviceCount=%d",
                    state.settings.audioOutputDeviceIndex,
                    savedOutputDeviceName.c_str(),
                    (int)devices.size());
#endif
                resolvedOutputDeviceIndex = -1;
                state.settings.audioOutputDeviceIndex = -1;
                state.settings.audioOutputDeviceName.clear();
            } else {
                state.settings.audioOutputDeviceIndex = resolvedOutputDeviceIndex;
            }
        }
        state.audioEngine.switchOutputDevice(resolvedOutputDeviceIndex);
    }

    // Waveform visualization options
    // Older builds stored this switch as waveformColorMode (0 classic / 1 colored); honor it until
    // the new key has been written once.
    const bool legacySpectralColor =
        ParseInt(kv["waveformColorMode"], static_cast<int>(state.waveformColorMode)) ==
        static_cast<int>(WaveformColorMode::FrequencyColored);
    state.waveformColorMode = ParseBool(kv["waveformSpectralColorEnabled"], legacySpectralColor)
        ? WaveformColorMode::FrequencyColored : WaveformColorMode::Classic;
    state.waveformPalette = WaveformSpectralColor::NormalizePalette({
        ParseInt(kv["waveformPaletteStart"], state.waveformPalette.start),
        ParseInt(kv["waveformPaletteEnd"], state.waveformPalette.end),
        ParseInt(kv["waveformPaletteSteps"], state.waveformPalette.steps)});
    state.showLoudnessMeter = kEnableLufsUiAndDetection
        ? ParseBool(kv["showLoudnessMeter"], state.showLoudnessMeter)
        : false;
    state.showSpectrogram = ParseBool(kv["showSpectrogram"], state.showSpectrogram);
    state.showLoudnessOverlay = ParseBool(kv["showLoudnessOverlay"], state.showLoudnessOverlay);
    state.spectrogramBlend = ParseFloat(kv["spectrogramBlend"], state.spectrogramBlend);
    state.spectrogramFFTSize = ParseInt(kv["spectrogramFFTSize"], state.spectrogramFFTSize);
    state.spectrogramSplit = ParseBool(kv["spectrogramSplit"], state.spectrogramSplit);
    state.scanWorkerThreads = std::clamp(ParseInt(kv["scanWorkerThreads"], state.scanWorkerThreads), 0, 64);
    const int spectrogramPresetVersion = ParseInt(kv["spectrogramReadablePresetVersion"], 0);
    if (ShouldApplyReadableSpectrogramPresetMigration(
            spectrogramPresetVersion,
            state.spectrogramFFTSize,
            state.spectrogramSplit,
            state.spectrogramBlend)) {
        const auto preset = GetReadableSpectrogramPreset();
        state.spectrogramBlend = preset.blend;
        state.spectrogramFFTSize = preset.fftSize;
        state.spectrogramTexWidth = preset.textureWidth;
        state.spectrogramSplit = preset.split;
        state.spectrogramNeedsUpdate = true;
    }

    // File type visibility filters
    state.showWAV = ParseBool(kv["showWAV"], state.showWAV);
    state.showMP3 = ParseBool(kv["showMP3"], state.showMP3);
    state.showFLAC = ParseBool(kv["showFLAC"], state.showFLAC);
    state.showOGG = ParseBool(kv["showOGG"], state.showOGG);
    state.showAIFF = ParseBool(kv["showAIFF"], state.showAIFF);
    state.showM4A = ParseBool(kv["showM4A"], state.showM4A);
    state.showWMA = ParseBool(kv["showWMA"], state.showWMA);
    state.showOther = ParseBool(kv["showOther"], state.showOther);
    state.showLosslessWavPack = ParseBool(kv["showLosslessWavPack"], state.showLosslessWavPack);
    state.showClipPackage = ParseBool(kv["showClipPackage"], state.showClipPackage);
    // WV used to be grouped under "Other"; when the new key is absent derive the
    // legacy visibility so upgrading does not reveal or hide WavPack unexpectedly.
    {
        auto itShowWv = kv.find("showWV");
        if (itShowWv != kv.end()) {
            state.showWv = ParseBool(itShowWv->second, state.showWv);
        } else {
            state.showWv = state.showOther || state.showLosslessWavPack;
        }
    }

    // Personal preferences
    auto itUserName = kv.find("userName");
    if (itUserName != kv.end()) state.settings.userName = itUserName->second;
    auto itHasCustomAvatar = kv.find("hasCustomAvatar");
    if (itHasCustomAvatar != kv.end()) state.settings.hasCustomAvatar = (itHasCustomAvatar->second == "1");
    {
        auto it = kv.find("diceBearAvatarIndex");
        if (it != kv.end()) {
            const int v = std::atoi(it->second.c_str());
            state.settings.diceBearAvatarIndex = (v >= 1 && v <= 36) ? v : 0;
        }
    }
    auto itExportPath = kv.find("defaultExportPath");
    if (itExportPath != kv.end()) state.settings.defaultExportPath = itExportPath->second;
    {
        const int maxFolderStrategy = std::max(0, (int)TransferEngine::getFolderStrategyList().size() - 1);
        const int maxFileType = std::max(0, (int)TransferEngine::getFileTypeChoices().size() - 1);
        const int maxExistingBehavior = std::max(0, (int)TransferEngine::getExistingBehaviorChoices().size() - 1);
        state.settings.defaultTransferFolderStrategy = std::clamp(
            ParseInt(kv["defaultTransferFolderStrategy"], state.settings.defaultTransferFolderStrategy),
            0, maxFolderStrategy);
        state.settings.defaultTransferFileType = std::clamp(
            ParseInt(kv["defaultTransferFileType"], state.settings.defaultTransferFileType),
            0, maxFileType);
        state.settings.defaultTransferExistingBehavior = std::clamp(
            ParseInt(kv["defaultTransferExistingBehavior"], state.settings.defaultTransferExistingBehavior),
            0, maxExistingBehavior);
        state.settings.defaultTransferUseSourceFormat = ParseBool(
            kv["defaultTransferUseSourceFormat"], state.settings.defaultTransferUseSourceFormat);
        state.settings.defaultTransferEmbedMetadata = ParseBool(
            kv["defaultTransferEmbedMetadata"], state.settings.defaultTransferEmbedMetadata);
    }
    {
        auto itPattern = kv.find("namingPattern");
        if (itPattern != kv.end() && !itPattern->second.empty()) {
            state.settings.namingPattern = itPattern->second;
        }
        auto itPresetName = kv.find("namingPresetName");
        if (itPresetName != kv.end()) state.settings.namingPresetName = itPresetName->second;
        state.settings.namingCustomPresets.clear();
        int namingPresetCount = ParseInt(kv["namingCustomPresetCount"], 0);
        if (namingPresetCount < 0) namingPresetCount = 0;
        for (int i = 0; i < namingPresetCount; ++i) {
            const std::string prefix = "namingPreset" + std::to_string(i) + "_";
            auto itName = kv.find(prefix + "name");
            if (itName == kv.end() || itName->second.empty()) continue;
            NamingPreset preset;
            preset.name = itName->second;
            preset.pattern = kv[prefix + "pattern"];
            preset.maxLength = ParseInt(kv[prefix + "maxLength"], 255);
            preset.description = kv[prefix + "description"];
            state.settings.namingCustomPresets.push_back(std::move(preset));
        }
        snprintf(state.namingPatternBuffer, sizeof(state.namingPatternBuffer),
                 "%s", state.settings.namingPattern.c_str());
        state.namingPresetIndex = -1;
    }

    // Load the cover-generation API key from Windows Credential Manager.
    state.settings.aiAutoSaveTranscription = ParseBool(kv["aiAutoSaveTranscription"], state.settings.aiAutoSaveTranscription);
    state.settings.loudnessNormEnabled = ParseBool(kv["loudnessNormEnabled"], state.settings.loudnessNormEnabled);
    { auto it = kv.find("loudnessNormTargetLUFS"); if (it != kv.end()) try { state.settings.loudnessNormTargetLUFS = std::stof(it->second); } catch(...) {} }

    // 多声道路由 (F-033)
    state.settings.monitorLayout   = std::clamp(ParseInt(kv["monitorLayout"],   state.settings.monitorLayout),   0, 6);
    state.settings.downmixMode     = std::clamp(ParseInt(kv["downmixMode"],     state.settings.downmixMode),     0, 2);
    state.settings.binauralMonitor = ParseBool(kv["binauralMonitor"], state.settings.binauralMonitor);
    { auto it = kv.find("downmixCenterDb");   if (it != kv.end()) try { state.settings.downmixCenterDb   = std::stof(it->second); } catch(...) {} }
    { auto it = kv.find("downmixSurroundDb"); if (it != kv.end()) try { state.settings.downmixSurroundDb = std::stof(it->second); } catch(...) {} }

    state.settings.rememberLastFolder = ParseBool(kv["rememberLastFolder"], state.settings.rememberLastFolder);
    state.settings.showWelcomeOnStartup = ParseBool(kv["showWelcomeOnStartup"], state.settings.showWelcomeOnStartup);
    state.settings.searchRealtime = ParseBool(kv["searchRealtime"], state.settings.searchRealtime);
    state.settings.autoRenameTabBySearch = ParseBool(kv["autoRenameTabBySearch"], state.settings.autoRenameTabBySearch); // 读取自动重命名
    // [已移除 WebUI]
    state.settings.closeButtonAction = std::clamp(ParseInt(kv["closeButtonAction"], state.settings.closeButtonAction), 0, 2);
    state.settings.suggestSourceMode = std::clamp(ParseInt(kv["suggestSourceMode"], state.settings.suggestSourceMode), 0, 2);
    state.settings.trayMinimizeHintShown = ParseBool(kv["trayMinimizeHintShown"], state.settings.trayMinimizeHintShown);
    state.settings.defaultPlayerPrompted = ParseBool(kv["defaultPlayerPrompted"], state.settings.defaultPlayerPrompted);
    state.settings.suppressConfirmDialogs = ParseBool(kv["suppressConfirmDialogs"], state.settings.suppressConfirmDialogs);
    state.settings.defaultVolume = ParseFloat(kv["defaultVolume"], state.settings.defaultVolume);
    state.settings.defaultPitch = ParseFloat(kv["defaultPitch"], state.settings.defaultPitch);
    state.settings.pitchRange = ParseFloat(kv["pitchRange"], state.settings.pitchRange);
    state.settings.skipLeadingSilence = ParseBool(kv["skipLeadingSilence"], state.settings.skipLeadingSilence);
    state.settings.silenceThresholdDb = ParseFloat(kv["silenceThresholdDb"], state.settings.silenceThresholdDb);
    // Legacy compatibility: the old 1s preroll has been retired. Always load as 0.
    state.settings.silencePrerollMs = 0.0f;
    state.settings.stopPlaybackOnScan = ParseBool(kv["stopPlaybackOnScan"], state.settings.stopPlaybackOnScan);
    state.settings.autoReconcileOnStartup = ParseBool(kv["autoReconcileOnStartup"], state.settings.autoReconcileOnStartup);
    state.settings.stopCacheOnMouseMove = ParseBool(kv["stopCacheOnMouseMove"], state.settings.stopCacheOnMouseMove);
    state.dragCursorStyle = ParseInt(kv["dragCursorStyle"], state.dragCursorStyle);

    // Global hotkey: show manager
    state.settings.enableShowManagerHotkey = ParseBool(kv["enableShowManagerHotkey"], state.settings.enableShowManagerHotkey);
    {
        int keyVal = ParseInt(kv["showManagerHotkeyKey"], (int)state.settings.showManagerHotkey.key);
        state.settings.showManagerHotkey.key = (ImGuiKey)keyVal;
        state.settings.showManagerHotkey.ctrl = ParseBool(kv["showManagerHotkeyCtrl"], state.settings.showManagerHotkey.ctrl);
        state.settings.showManagerHotkey.shift = ParseBool(kv["showManagerHotkeyShift"], state.settings.showManagerHotkey.shift);
        state.settings.showManagerHotkey.alt = ParseBool(kv["showManagerHotkeyAlt"], state.settings.showManagerHotkey.alt);
    }

    // Database path / recent databases
    auto itDb = kv.find("currentDbPath");
    if (itDb != kv.end()) {
        state.currentDbPathUtf8 = ResolveCanonicalHarkenSearchDatabasePathUtf8(itDb->second);
    }
    int recentCount = ParseInt(kv["recentDbCount"], 0);
    state.recentDbPathsUtf8.clear();
    for (int i = 0; i < recentCount; ++i) {
        auto it = kv.find("recentDb" + std::to_string(i));
        if (it != kv.end() && !it->second.empty()) {
            const std::string path = ResolveCanonicalHarkenSearchDatabasePathUtf8(it->second);
            if (!path.empty() &&
                std::find(state.recentDbPathsUtf8.begin(), state.recentDbPathsUtf8.end(), path) == state.recentDbPathsUtf8.end()) {
                state.recentDbPathsUtf8.push_back(path);
            }
        }
    }

    // Tab system
    int tabCount = ParseInt(kv["tabCount"], 0);
    state.activeTabIndex = ParseInt(kv["activeTabIndex"], 0);
    state.nextTabId = ParseInt(kv["nextTabId"], 1);
    if (tabCount > 0) {
        state.listTabs.clear();
        for (int i = 0; i < tabCount; i++) {
            std::string prefix = "tab" + std::to_string(i) + "_";
            ListTab tab;
            tab.id = ParseInt(kv[prefix + "id"], i + 1);
            auto itName = kv.find(prefix + "name");
            if (itName != kv.end()) tab.name = SanitizeTabNameFromSettings(itName->second);
            else tab.name = std::string(L(Misc_TabPrefix)) + std::to_string(tab.id);
            if (tab.name.empty()) {
                tab.name = (i == 0)
                    ? std::string(L(Misc_AllFiles))
                    : std::string(L(Misc_TabPrefix)) + std::to_string(tab.id);
            }
            {
                const int savedViewMode = ParseInt(kv[prefix + "viewMode"], (int)ViewMode::Database);
                tab.viewMode = MapLegacyViewMode(savedViewMode);
                if (savedViewMode == 2) {
                    tab.viewMode = ViewMode::Database; // former Favorites
                }
            }
            {
                const int savedBrowserScope = ParseInt(kv[prefix + "browserScope"], (int)BrowserScope::CurrentDir);
                tab.browserScope = (savedBrowserScope == (int)BrowserScope::RecursiveAudio)
                    ? (int)BrowserScope::RecursiveAudio
                    : (int)BrowserScope::CurrentDir;
            }
            tab.folderFilterActive = ParseBool(kv[prefix + "folderFilterActive"], false);
            auto itFolder = kv.find(prefix + "selectedFolderPath");
            // T2.6: tab 反序列化也走 canonical
            if (itFolder != kv.end()) tab.selectedFolderPath = HarkenSearch::CanonicalFolderPath(itFolder->second);
            tab.coverFilterActive = ParseBool(kv[prefix + "coverFilterActive"], false);
            auto itCoverPath = kv.find(prefix + "coverFilterPath");
            if (itCoverPath != kv.end()) tab.coverFilterPath = itCoverPath->second;
            tab.coverFilterIndex = ParseInt(kv[prefix + "coverFilterIndex"], 0);
            if (!tab.coverFilterActive) tab.coverFilterPath.clear();
            auto itQuery = kv.find(prefix + "findSameFilenameQuery");
            if (itQuery != kv.end()) tab.findSameFilenameQuery = itQuery->second;
            tab.findSameFilenameActive = ParseBool(kv[prefix + "findSameFilenameActive"], false);
            tab.selectedPlaylistId = ParseInt(kv[prefix + "selectedPlaylistId"], -1);
            tab.playlistAggregatedView = ParseBool(kv[prefix + "playlistAggregatedView"], false);
            tab.tabColor = ParseInt(kv[prefix + "tabColor"], -1);
            state.listTabs.push_back(tab);
        }
        // Ensure nextTabId is at least max(tab.id) + 1
        for (const auto& tab : state.listTabs) {
            if (tab.id >= state.nextTabId) state.nextTabId = tab.id + 1;
        }
    }

    // Tab presets (F-033)
    {
        state.tabPresets.clear();
        int pCount = ParseInt(kv["tabPresetCount"], 0);
        if (pCount < 0) pCount = 0;
        if (pCount > AppState::kMaxTabPresets) pCount = AppState::kMaxTabPresets;
        state.tabPresets.reserve((size_t)pCount);
        for (int pi = 0; pi < pCount; ++pi) {
            std::string pp = "tabPreset" + std::to_string(pi) + "_";
            TabPreset p;
            auto itName = kv.find(pp + "name");
            if (itName == kv.end() || itName->second.empty()) continue;
            p.name        = RepairUtf8AsAnsiMojibakeForSettings(itName->second);
            p.activeIndex = ParseInt(kv[pp + "activeIndex"], 0);
            p.createdAt   = (int64_t)ParseInt(kv[pp + "createdAt"], 0);
            p.pinned      = ParseBool(kv[pp + "pinned"], false);

            int tCount = ParseInt(kv[pp + "tabCount"], 0);
            if (tCount < 0) tCount = 0;
            if (tCount > AppState::kMaxTabsPerPreset) tCount = AppState::kMaxTabsPerPreset;
            p.tabs.reserve((size_t)tCount);
            for (int ti = 0; ti < tCount; ++ti) {
                std::string tp = pp + "tab" + std::to_string(ti) + "_";
                TabPresetEntry e;
                auto itEn = kv.find(tp + "name");
                if (itEn != kv.end()) e.name = RepairUtf8AsAnsiMojibakeForSettings(itEn->second);
                e.viewMode = (int)MapLegacyViewMode(ParseInt(kv[tp + "viewMode"], 0));
                {
                    const int savedBrowserScope = ParseInt(kv[tp + "browserScope"], (int)BrowserScope::CurrentDir);
                    e.browserScope = (savedBrowserScope == (int)BrowserScope::RecursiveAudio)
                        ? (int)BrowserScope::RecursiveAudio
                        : (int)BrowserScope::CurrentDir;
                }
                auto itSb = kv.find(tp + "searchBuffer");
                if (itSb != kv.end()) e.searchBuffer = itSb->second;
                auto itFp = kv.find(tp + "selectedFolderPath");
                // T2.6: tabs entry 反序列化也走 canonical
                if (itFp != kv.end()) e.selectedFolderPath = HarkenSearch::CanonicalFolderPath(itFp->second);
                e.folderFilterActive = ParseBool(kv[tp + "folderFilterActive"], false);
                e.coverFilterActive = ParseBool(kv[tp + "coverFilterActive"], false);
                auto itCp = kv.find(tp + "coverFilterPath");
                if (itCp != kv.end()) e.coverFilterPath = itCp->second;
                e.coverFilterIndex = ParseInt(kv[tp + "coverFilterIndex"], 0);
                if (!e.coverFilterActive) e.coverFilterPath.clear();
                auto itFs = kv.find(tp + "findSameFilenameQuery");
                if (itFs != kv.end()) e.findSameFilenameQuery = itFs->second;
                e.findSameFilenameActive = ParseBool(kv[tp + "findSameFilenameActive"], false);
                e.selectedPlaylistId = ParseInt(kv[tp + "selectedPlaylistId"], -1);
                e.tabColor = ParseInt(kv[tp + "tabColor"], -1);
                p.tabs.push_back(std::move(e));
            }
            if (p.tabs.empty()) continue;
            if (p.activeIndex < 0 || p.activeIndex >= (int)p.tabs.size()) p.activeIndex = 0;
            state.tabPresets.push_back(std::move(p));
        }
    }

    // Saved searches
    {
        state.savedSearches.clear();
        int count = ParseInt(kv["savedSearchCount"], 0);
        if (count < 0) count = 0;
        if (count > AppState::kMaxSavedSearches) count = AppState::kMaxSavedSearches;
        state.savedSearches.reserve((size_t)count);
        for (int i = 0; i < count; ++i) {
            std::string prefix = "savedSearch" + std::to_string(i) + "_";
            SavedSearchEntry e;
            auto itName = kv.find(prefix + "name");
            if (itName == kv.end() || itName->second.empty()) continue;
            e.name = itName->second;
            e.createdAt = (int64_t)ParseInt(kv[prefix + "createdAt"], 0);
            e.lastUsed = (int64_t)ParseInt(kv[prefix + "lastUsed"], 0);
            e.pinned = ParseBool(kv[prefix + "pinned"], false);
            e.snapshot.viewMode = MapLegacyViewMode(ParseInt(kv[prefix + "viewMode"], (int)ViewMode::Database));
            {
                const int savedBrowserScope = ParseInt(kv[prefix + "browserScope"], (int)BrowserScope::CurrentDir);
                e.snapshot.browserScope = (savedBrowserScope == (int)BrowserScope::RecursiveAudio)
                    ? (int)BrowserScope::RecursiveAudio
                    : (int)BrowserScope::CurrentDir;
            }
            e.snapshot.folderFilterActive = ParseBool(kv[prefix + "folderFilterActive"], false);
            auto itFolder = kv.find(prefix + "selectedFolderPath");
            if (itFolder != kv.end()) e.snapshot.selectedFolderPath = HarkenSearch::CanonicalFolderPath(itFolder->second);
            e.snapshot.coverFilterActive = ParseBool(kv[prefix + "coverFilterActive"], false);
            auto itCover = kv.find(prefix + "coverFilterPath");
            if (itCover != kv.end()) e.snapshot.coverFilterPath = itCover->second;
            e.snapshot.coverFilterIndex = ParseInt(kv[prefix + "coverFilterIndex"], 0);
            auto itSearch = kv.find(prefix + "searchText");
            if (itSearch != kv.end()) e.snapshot.searchText = itSearch->second;
            e.snapshot.selectedPlaylistId = ParseInt(kv[prefix + "selectedPlaylistId"], -1);
            e.snapshot.findSameFilenameActive = ParseBool(kv[prefix + "findSameFilenameActive"], false);
            auto itSame = kv.find(prefix + "findSameFilenameQuery");
            if (itSame != kv.end()) e.snapshot.findSameFilenameQuery = itSame->second;
            state.savedSearches.push_back(std::move(e));
        }
    }

    // Load custom shortcuts
    static_assert(static_cast<int>(ShortcutAction::SendToDAW1) == 31);
    for (int i = 0; i < SHORTCUT_COUNT; i++) {
        std::string prefix = "shortcut" + std::to_string(PersistedShortcutIndex(g_shortcuts[i].action)) + "_";
        auto itKey = kv.find(prefix + "key");
        if (itKey != kv.end()) {
            int keyVal = ParseInt(itKey->second, (int)ImGuiKey_None);
            if (keyVal != (int)ImGuiKey_None) {
                g_shortcuts[i].customKey.key = (ImGuiKey)keyVal;
                g_shortcuts[i].customKey.ctrl = ParseBool(kv[prefix + "ctrl"], false);
                g_shortcuts[i].customKey.shift = ParseBool(kv[prefix + "shift"], false);
                g_shortcuts[i].customKey.alt = ParseBool(kv[prefix + "alt"], false);
            }
        }
    }

    // Load folder shortcuts.
    {
        state.folderShortcuts.clear();
        int count = ParseInt(kv["folderShortcutCount"], 0);
        if (count < 0) count = 0;
        if (count > 100) count = 100; // 安全上限
        for (int i = 0; i < count; ++i) {
            std::string prefix = "folderShortcut" + std::to_string(i) + "_";
            FolderShortcut sc;
            sc.name = kv[prefix + "name"];
            sc.path = kv[prefix + "path"];
            sc.openInBrowser = ParseBool(kv[prefix + "openInBrowser"], false);
            if (sc.name.empty() || sc.path.empty()) continue;
            state.folderShortcuts.push_back(std::move(sc));
        }
    }

    // F-034: Column view presets
    {
        auto itCount = kv.find("columnPresetCount");
        if (itCount == kv.end() || itCount->second == "0") {
            // First launch or old settings — init defaults, then migrate legacy int if present
            InitDefaultColumnPresets(state);
            auto itOld = kv.find("columnViewPreset");
            if (itOld != kv.end()) {
                int oldVal = ParseInt(itOld->second, 1);
                state.activeColumnPreset = std::max(0, std::min(oldVal - 1, 3));
            }
        } else {
            int count = ParseInt(itCount->second, 0);
            state.columnPresets.resize(count);
            for (int i = 0; i < count; ++i) {
                std::string p = "cp" + std::to_string(i) + "_";
                auto it = kv.find(p + "name");
                if (it != kv.end()) state.columnPresets[i].name = it->second;
                state.columnPresets[i].showMeter = ParseBool(kv[p + "meter"],   false);
                state.columnPresets[i].builtIn   = ParseBool(kv[p + "builtIn"], false);
                const bool hasTrialUseColumn = kv.find(p + "col15") != kv.end();
                const bool hasKeywordsSlot = kv.find(p + "col14") != kv.end();
                if (hasKeywordsSlot) {
                    for (int column = 0; column < kColumnViewPresetFieldCount; ++column) {
                        const int savedColumn = column + (hasTrialUseColumn && column > 0 ? 1 : 0);
                        state.columnPresets[i].col[column] =
                            ParseBool(kv[p + "col" + std::to_string(savedColumn)], false);
                    }
                } else {
                    for (int c = 0; c < 5; ++c)
                        state.columnPresets[i].col[c] = ParseBool(kv[p + "col" + std::to_string(c)], false);
                    state.columnPresets[i].col[5] = false;
                    // 14 = pre-Keywords field count; shift by 1 to make room for Keywords at index 5
                    for (int legacy = 5; legacy < 14; ++legacy)
                        state.columnPresets[i].col[legacy + 1] = ParseBool(kv[p + "col" + std::to_string(legacy)], false);
                }
            }
            state.activeColumnPreset = ParseInt(kv["activeColumnPreset"], 0);
            state.activeColumnPreset = std::max(0, std::min(state.activeColumnPreset,
                                                             (int)state.columnPresets.size() - 1));
            if (state.columnPresets.empty()) InitDefaultColumnPresets(state);
        }
        // Sync legacy field
        if (!state.columnPresets.empty() && state.columnPresets[state.activeColumnPreset].builtIn)
            state.columnViewPreset = state.activeColumnPreset + 1;
        else
            state.columnViewPreset = 0;
    }

    // F-034 S3: load Send-to-Wwise transfer config from sibling JSON. Silent
    // on missing file (first-run default); surfaces parse errors via return
    // but we don't block app startup — the config just stays at defaults
    // and the Transfer panel will flag the issue next time the user opens it.
    std::string wwiseLoadErr;
    aura::wwise::loadActiveTransferConfig(g_appSettingsPathUtf8, &wwiseLoadErr);
}

// F-034: Populate the 4 built-in column-view presets.
// Call when no saved presets are found (first launch or migration).
void InitDefaultColumnPresets(AppState& state) {
    state.columnPresets.clear();
    // Index layout: Dur,Fmt,Size,SR,Desc,Keywords,Ch,Cat,Art,Album,BPM,Key,Mood,Date,FilePath
    //               [0] [1]  [2] [3] [4] [5]       [6] [7] [8] [9]  [10][11][12] [13] [14]
    ColumnViewPreset sfx;
    sfx.name = "SFX";
    sfx.col[0]=true; sfx.col[1]=true; sfx.col[2]=false; sfx.col[3]=true;
    sfx.col[4]=false; sfx.col[5]=false; sfx.col[6]=true; sfx.col[7]=true;
    sfx.col[8]=false; sfx.col[9]=false; sfx.col[10]=false; sfx.col[11]=false; sfx.col[12]=false;
    sfx.col[13]=false; sfx.col[14]=true;  // UX-112: SFX folks care where a sample came from
    sfx.showMeter=false; sfx.builtIn=true;

    ColumnViewPreset music;
    music.name = "Music";
    music.col[0]=true; music.col[1]=false; music.col[2]=false; music.col[3]=false;
    music.col[4]=false; music.col[5]=false; music.col[6]=false; music.col[7]=false;
    music.col[8]=true; music.col[9]=true; music.col[10]=true; music.col[11]=true; music.col[12]=true;
    music.col[13]=false; music.col[14]=false;
    music.showMeter=false; music.builtIn=true;

    ColumnViewPreset meta;
    meta.name = "Meta";
    meta.col[0]=true; meta.col[1]=false; meta.col[2]=false; meta.col[3]=false;
    meta.col[4]=true; meta.col[5]=true; meta.col[6]=false; meta.col[7]=true;
    meta.col[8]=true; meta.col[9]=false; meta.col[10]=false; meta.col[11]=false; meta.col[12]=false;
    meta.col[13]=true; meta.col[14]=true;  // UX-112: metadata review naturally includes path audit
    meta.showMeter=false; meta.builtIn=true;

    ColumnViewPreset loud;
    loud.name = "Loud";
    loud.col[0]=true; loud.col[1]=true; loud.col[2]=false; loud.col[3]=true;
    loud.col[4]=false; loud.col[5]=false; loud.col[6]=false; loud.col[7]=false;
    loud.col[8]=false; loud.col[9]=false; loud.col[10]=false; loud.col[11]=false; loud.col[12]=false;
    loud.col[13]=false; loud.col[14]=false;
    loud.showMeter=true; loud.builtIn=true;

    state.columnPresets = {sfx, music, meta, loud};
}

bool TrySaveAppSettings(const AppState& state, std::optional<bool> monoModeOverride) {
    const auto persistedAppearance=harken::settings::AppearancePreview().ForPersistence(state.settings);
    if (g_appSettingsPathUtf8.empty()) {
        g_siliconFlowApiKeyStorageError.clear();
        return true;
    }
    std::vector<std::pair<std::string, std::string>> items;
    items.push_back({"similarDeep", state.similarSoundsDeep ? "1" : "0"});
    items.push_back({"similarPreset", std::to_string(static_cast<int>(state.similarSoundsPreset))});
    const auto sanitizeSavedTabName = [](const ListTab& tab) {
        const std::string sanitized = SanitizeTabNameFromSettings(tab.name);
        return sanitized.empty() ? std::string(L(Misc_AllFiles)) : sanitized;
    };

    // Panel states (new unified system)
    auto savePanel = [&](const std::string& prefix, const AppState::PanelState& p) {
        items.push_back({prefix + "_visible", p.visible ? "1" : "0"});
        items.push_back({prefix + "_floating", p.floating ? "1" : "0"});
        items.push_back({prefix + "_dockedWidth", std::to_string(p.dockedWidth)});
        items.push_back({prefix + "_dockedHeight", std::to_string(p.dockedHeight)});
        items.push_back({prefix + "_floatX", std::to_string(p.floatX)});
        items.push_back({prefix + "_floatY", std::to_string(p.floatY)});
        items.push_back({prefix + "_floatW", std::to_string(p.floatW)});
        items.push_back({prefix + "_floatH", std::to_string(p.floatH)});
        items.push_back({prefix + "_dockSide", std::to_string((int)p.dockSide)});
        items.push_back({prefix + "_monitorId", p.monitorId});
        if (p.hasMonitorRelative) {
            items.push_back({prefix + "_monitorRelX", std::to_string(p.monitorRelX)});
            items.push_back({prefix + "_monitorRelY", std::to_string(p.monitorRelY)});
        }
    };
    savePanel("panelSidebar", state.panelSidebar);
    savePanel("panelFileInfo", state.panelFileInfo);
    savePanel("panelWaveform", state.panelWaveform);
    savePanel("panelDatabase", state.panelDatabase);
    savePanel("panelUCSBrowser", state.panelUCSBrowser);
    savePanel("panelTagBrowser", state.panelTagBrowser);
    savePanel("panelWorkflow", state.panelWorkflow);
    savePanel("panelTransfer", state.panelTransfer);
    savePanel("panelBatchEdit", state.panelBatchEdit);
    savePanel("panelClipTracks", state.panelClipTracks);
    for (const auto& [key, value] : state.settings.pluginValues) items.push_back({key, value});
    for (const auto& panel : state.pluginPanels) {
        auto saved = panel.state;
        if (!panel.running) saved.visible = panel.wanted;
        savePanel(PluginPanelKey(panel), saved);
    }
    items.push_back({"dockTabGroups", state.dockTabGroups.Save()});
    if (state.dockTabGroups.Find("similar-sounds"))
        savePanel("panelDockSimilar", state.panelSimilarSounds);

    items.push_back({"fileInfoDetached", state.fileInfoDetached ? "1" : "0"});
    items.push_back({"folderBrowserDetached", state.folderBrowserDetached ? "1" : "0"});
    items.push_back({"fileInfoDockSide", std::to_string((int)state.fileInfoDockSide)});
    items.push_back({"sidebarDockSide", std::to_string((int)state.sidebarDockSide)});
    items.push_back({"infoPanelLayoutVersion", "1"});
    items.push_back({"infoPageVisibleMask", std::to_string(state.settings.infoPages.visibleMask)});
    items.push_back({"infoSelectedPage", std::to_string(state.settings.infoPages.selected)});
    items.push_back({"infoShowSimilarSounds", state.settings.infoPages.similarSoundsVisible ? "1" : "0"});

    // UI sizing
    items.push_back({"fontSize", std::to_string(state.settings.fontSize)});
    items.push_back({"readingFontSize", std::to_string(persistedAppearance.readingFontSize)});
    items.push_back({"uiScalePercent", std::to_string(aura::ui::dpi::ResolveInterfaceScalePercent(
        persistedAppearance.uiScalePercent))});
    items.push_back({"listFontSize", std::to_string(persistedAppearance.listFontSize)});
    const auto& fontFamilies = persistedAppearance.uiFontFamilies;
    items.push_back({"chineseFontFamily", fontFamilies.chinese ? UiFontFamilies::SourceHanSans : "default"});
    items.push_back({"englishFontFamily", fontFamilies.english ? UiFontFamilies::Inter : "default"});
    items.push_back({"numeralFontFamily", fontFamilies.numerals ? UiFontFamilies::JetBrainsMono : "default"});
    items.push_back({"rowHeight", std::to_string(persistedAppearance.rowHeight)});
    items.push_back({"listDensity", std::to_string((int)persistedAppearance.listDensity)});
    items.push_back({"settingsDialogWidth", std::to_string(state.settings.settingsDialogWidth)});
    items.push_back({"settingsDialogHeight", std::to_string(state.settings.settingsDialogHeight)});
    items.push_back({"waveformPanelHeight", std::to_string(state.settings.waveformPanelHeight)});
    items.push_back({"sidebarRelatedPathsHeight", std::to_string(state.settings.sidebarRelatedPathsHeight)});
    items.push_back({"meterWidth", std::to_string(state.settings.meterWidth)});
    items.push_back({"meterChannelLayout", std::to_string((int)state.settings.meterChannelLayout)});
    // [已移除 WebUI]
    auto savedAppearance = ThemeEditorAppearanceForSettings(state);
    if(harken::settings::AppearancePreview().Active()) {
        savedAppearance.theme=persistedAppearance.theme;
        savedAppearance.useCustomColors=persistedAppearance.useCustomColors;
    }
    if (const auto manual = harken::theme_schedule::ManualAppearanceForSettings(state)) {
        savedAppearance.theme = manual->theme;
        savedAppearance.useCustomColors = manual->useCustomColors;
    }
    items.push_back({"theme", std::to_string((int)savedAppearance.theme)});
    items.push_back({"themeScheduleMode", std::to_string((int)state.settings.themeScheduleMode)});
    items.push_back({"language", std::to_string((int)state.settings.language)});
    items.push_back({"customThemeName", state.settings.customThemeName});

    // Custom colors
    items.push_back({"useCustomColors", savedAppearance.useCustomColors ? "1" : "0"});
    items.push_back({"customAccentR", std::to_string(state.settings.customAccentColor.x)});
    items.push_back({"customAccentG", std::to_string(state.settings.customAccentColor.y)});
    items.push_back({"customAccentB", std::to_string(state.settings.customAccentColor.z)});
    items.push_back({"customWaveformR", std::to_string(state.settings.customWaveformColor.x)});
    items.push_back({"customWaveformG", std::to_string(state.settings.customWaveformColor.y)});
    items.push_back({"customWaveformB", std::to_string(state.settings.customWaveformColor.z)});
    items.push_back({"customVolumeR", std::to_string(state.settings.customVolumeColor.x)});
    items.push_back({"customVolumeG", std::to_string(state.settings.customVolumeColor.y)});
    items.push_back({"customVolumeB", std::to_string(state.settings.customVolumeColor.z)});
    items.push_back({"customTextR", std::to_string(state.settings.customTextColor.x)});
    items.push_back({"customTextG", std::to_string(state.settings.customTextColor.y)});
    items.push_back({"customTextB", std::to_string(state.settings.customTextColor.z)});
    items.push_back({"customBgR", std::to_string(state.settings.customBgColor.x)});
    items.push_back({"customBgG", std::to_string(state.settings.customBgColor.y)});
    items.push_back({"customBgB", std::to_string(state.settings.customBgColor.z)});

    // View/filter
    items.push_back({"viewMode", std::to_string((int)state.viewMode)});
    items.push_back({"browserScope", std::to_string((int)state.fileBrowser.getScope())});
    items.push_back({"folderFilterActive", state.folderFilterActive ? "1" : "0"});
    items.push_back({"selectedFolderPath", state.selectedFolderPath});

    // Product mode (F-033)
    items.push_back({"productMode", std::to_string((int)state.settings.productMode)});

    // Playback/UI behavior
    items.push_back({"playbackMode", std::to_string((int)state.settings.playbackMode)});
    items.push_back({"autoplayOnSelect", state.settings.autoplayOnSelect ? "1" : "0"});
    items.push_back({"autoplayFolderOnClick", state.settings.autoplayFolderOnClick ? "1" : "0"});
    items.push_back({"showMilliseconds", state.settings.showMilliseconds ? "1" : "0"});
    items.push_back({"showFrameNumber", state.settings.showFrameNumber ? "1" : "0"});
    items.push_back({"hideWindowOnDrag", state.settings.hideWindowOnDrag ? "1" : "0"});
    items.push_back({"pausePlaybackOnDragStart", state.settings.pausePlaybackOnDragStart ? "1" : "0"});
    items.push_back({"folderTreePathMode", std::to_string(static_cast<int>(state.settings.folderTreePathMode))});
    items.push_back({"hideWindowOnDragDelayMs", std::to_string(state.settings.hideWindowOnDragDelayMs)});
    items.push_back({"showFileExtension", state.settings.showFileExtension ? "1" : "0"});
    items.push_back({"tabRandomColor", state.settings.tabRandomColor ? "1" : "0"});
    items.push_back({"showGuidedMode", state.settings.showGuidedMode ? "1" : "0"});
    items.push_back({"keepHarkenSearchOutputProcessingSuffix", state.settings.keepHarkenSearchOutputProcessingSuffix ? "1" : "0"});
#ifdef __APPLE__
    items.push_back({"preventDiskIdleWhileOpen", state.settings.preventDiskIdleWhileOpen ? "1" : "0"});
#endif
    items.push_back({"waveformDisplayMode", std::to_string(state.settings.waveformDisplayMode)});
    items.push_back({"waveformStyle", std::to_string(state.settings.waveformStyle)});
    items.push_back({"miniWaveformRmsBodyStyle", state.settings.miniWaveformRmsBodyStyle ? "1" : "0"});
    items.push_back({"showLoudnessMeter", state.settings.showLoudnessMeter ? "1" : "0"});
    items.push_back({"showRMSMeter", state.settings.showRMSMeter ? "1" : "0"});
    items.push_back({"showTruePeakMeter", state.settings.showTruePeakMeter ? "1" : "0"});
    items.push_back({"defaultFrameRate", std::to_string(state.settings.defaultFrameRate)});
    items.push_back({"randomSampleSize", std::to_string(state.settings.randomSampleSize)});
    items.push_back({"autoCacheWaveforms", state.settings.autoCacheWaveforms ? "1" : "0"});
    items.push_back({"idleAssetBackfillEnabled", state.settings.idleAssetBackfillEnabled ? "1" : "0"});
    items.push_back({"idleAssetBackfillDelayMinutes",
                     std::to_string(std::clamp(state.settings.idleAssetBackfillDelayMinutes, 1, 240))});
    items.push_back({"cacheWaveformsOnScanSchema", std::to_string(kCacheWaveformsOnScanSchema)});
    items.push_back({"cacheWaveformsOnScan", state.settings.cacheWaveformsOnScan ? "1" : "0"});
    items.push_back({"continuousPlayback", state.settings.continuousPlayback ? "1" : "0"});
    items.push_back({"shufflePlayback", state.settings.shufflePlayback ? "1" : "0"});
    items.push_back({"listeningMode", std::to_string((int)state.settings.listeningMode)});
    items.push_back({"playerSelectionLink", state.settings.playerSelectionLink ? "1" : "0"});
    items.push_back({"showMascot", state.settings.showMascot ? "1" : "0"});
    items.push_back({"showClickRipple", state.settings.showClickRipple ? "1" : "0"});

    // Save sidebar module visibility.
    items.push_back({"showViewMode", state.settings.showViewMode ? "1" : "0"});
    items.push_back({"showFolderTree", state.settings.showFolderTree ? "1" : "0"});
    items.push_back({"showRelatedPaths", state.settings.showRelatedPaths ? "1" : "0"});
    items.push_back({"showMetadataFilter", state.settings.showMetadataFilter ? "1" : "0"});
    items.push_back({"showPlaylists", state.settings.showPlaylists ? "1" : "0"});
    items.push_back({"showPlaylistQuickBar", state.settings.showPlaylistQuickBar ? "1" : "0"});
    {
        std::string orderCsv;
        for (int64_t id : state.settings.playlistQuickBarOrder) {
            if (id <= 0) continue;
            if (!orderCsv.empty()) orderCsv += ",";
            orderCsv += std::to_string(id);
        }
        items.push_back({"playlistQuickBarOrder", orderCsv});
    }
    {
        std::string hiddenCsv;
        for (int64_t id : state.settings.playlistQuickBarHiddenIds) {
            if (id <= 0) continue;
            if (!hiddenCsv.empty()) hiddenCsv += ",";
            hiddenCsv += std::to_string(id);
        }
        items.push_back({"playlistQuickBarHiddenIds", hiddenCsv});
    }
    items.push_back({"showTagCloud", state.settings.showTagCloud ? "1" : "0"});
    items.push_back({"showFolderShortcuts", state.settings.showFolderShortcuts ? "1" : "0"});

    // Save sidebar section, size, and ordering state.
    items.push_back({"activeSidebarSection", std::to_string(state.settings.activeSidebarSection)});
    items.push_back({"sidebarSize", std::to_string((int)state.settings.sidebarSize)});
    {
        std::string ordCsv;
        for (int i = 0; i < AppSettings::kSidebarSectionCount; i++) {
            if (i) ordCsv += ",";
            ordCsv += std::to_string(state.settings.sidebarSectionOrder[i]);
        }
        items.push_back({"sidebarSectionOrder", ordCsv});
    }

    // Diagnostics mode
    items.push_back({"diagnosticMode", state.settings.diagnosticMode ? "1" : "0"});
    items.push_back({"showDiagnosticOverlay", state.settings.showDiagnosticOverlay ? "1" : "0"});
    items.push_back({"showGMPanel", state.settings.showGMPanel ? "1" : "0"});
    if (!state.settings.diagnosticListenCategory.empty())
        items.push_back({"diagnosticListenCategory", state.settings.diagnosticListenCategory});

    // Preserve trial metadata without rewriting retired license secrets.
    if (state.licenseState.trialStartTime > 0)
        items.push_back({"trialStartTime", std::to_string(state.licenseState.trialStartTime)});
    items.push_back({"trialDays", std::to_string(state.licenseState.trialDays)});
    if (state.licenseState.activationTime > 0)
        items.push_back({"licenseActivationTime", std::to_string(state.licenseState.activationTime)});

    // 保存性能参数
    items.push_back({"memoryProfile", std::to_string(state.settings.memoryProfile)});
    items.push_back({"fpsLimit", std::to_string(state.settings.fpsLimit)});
    items.push_back({"thumbnailMaxResolution", std::to_string(state.settings.thumbnailMaxResolution)});
    items.push_back({"threadLimit", std::to_string(state.settings.threadLimit)});
    items.push_back({"similarityAnalysisConcurrency",
                     std::to_string(std::clamp(state.settings.similarityAnalysisConcurrency, 1,
                                               HarkenSearch::kMaxSimilarityConcurrency))});
    items.push_back({"similarAnalysisReportWidth",
                     std::to_string(state.settings.similarAnalysisReportWidth)});
    items.push_back({"similarAnalysisReportHeight",
                     std::to_string(state.settings.similarAnalysisReportHeight)});

    // Send-to-DAW targets
    items.push_back({"reaperSetupNoticeDismissed", state.settings.reaperSetupNoticeDismissed ? "1" : "0"});
    items.push_back({"selectedDAWIndex", std::to_string(state.selectedDAWIndex)});
    items.push_back({"dawTargetCount", std::to_string(state.settings.dawTargets.size())});
    for (int i = 0; i < (int)state.settings.dawTargets.size(); ++i) {
        std::string prefix = "dawTarget" + std::to_string(i) + "_";
        const auto& dt = state.settings.dawTargets[i];
        items.push_back({prefix + "name", dt.name});
        items.push_back({prefix + "exePath", dt.exePath});
        items.push_back({prefix + "processName", dt.processName});
        items.push_back({prefix + "mode", std::to_string(static_cast<int>(dt.mode))});
        items.push_back({prefix + "httpPort", std::to_string(dt.httpPort)});
        items.push_back({prefix + "enabled", std::to_string(dt.enabled ? 1 : 0)});
        items.push_back({prefix + "fallback", std::to_string(dt.fallbackToClipboard ? 1 : 0)});
        items.push_back({prefix + "autoDetect", std::to_string(dt.autoDetect ? 1 : 0)});
        // S9: Pro Tools spot mode and track fallback (only meaningful for PT targets)
        items.push_back({prefix + "ptSpotMode", HarkenSearch::ProTools::SpotModeKey(dt.ptSpotMode)});
        items.push_back({prefix + "ptTrackFallback", HarkenSearch::ProTools::TrackFallbackKey(dt.ptTrackFallback)});
    }

    // 音频设置
    items.push_back({"audioOutputDeviceIndex", std::to_string(state.settings.audioOutputDeviceIndex)});
    items.push_back({"audioOutputDeviceName", state.settings.audioOutputDeviceName});
    items.push_back({"audioPeriodSizeMs", std::to_string(state.settings.audioPeriodSizeMs)});

    // Audio mode and volume
    const auto& transportVisibility = state.settings.transportEffectVisibility;
    items.push_back({"showTransportMono", transportVisibility.mono ? "1" : "0"});
    items.push_back({"showTransportReverse", transportVisibility.reverse ? "1" : "0"});
    items.push_back({"showTransportPan", transportVisibility.pan ? "1" : "0"});
    items.push_back({"showTransportSoundstage", transportVisibility.soundstage ? "1" : "0"});
    items.push_back({"showTransportEQ", transportVisibility.eq ? "1" : "0"});
    items.push_back({"monoMode", (monoModeOverride.value_or(transportVisibility.mono
        ? state.audioEngine.isMono() : state.hiddenMonoRestore)) ? "1" : "0"});
    items.push_back({"reverseVisibilityRestore", (transportVisibility.reverse ? state.pendingReverseRestore : state.hiddenReverseRestore) ? "1" : "0"});
    items.push_back({"volume", std::to_string(state.audioEngine.getVolume())});
    items.push_back({"pan", std::to_string(state.audioEngine.getRequestedPan())});
    items.push_back({"centerSense", std::to_string(state.audioEngine.getCenterSense())});
    items.push_back({"bassMonoFreq", std::to_string(state.audioEngine.getBassMonoFreq())});
    const MagicEQSettings magicEQ = state.audioEngine.getMagicEQUserSettings();
    items.push_back({"magicEqEnabled", magicEQ.enabled ? "1" : "0"});
    items.push_back({"magicEqMode", magicEQ.mode == MagicEQMode::Notch ? "notch" : "pass"});
    items.push_back({"magicEqSteepness", magicEQ.steepness == CenterSenseDsp::MagicEQSteepness::Soft ? "soft" :
        magicEQ.steepness == CenterSenseDsp::MagicEQSteepness::VerySteep ? "very-steep" :
        magicEQ.steepness == CenterSenseDsp::MagicEQSteepness::Brickwall ? "brickwall" : "steep"});
    items.push_back({"magicEqCenterFreq", std::to_string(magicEQ.centerFreq)});
    items.push_back({"magicEqHalfWidthPercent", std::to_string(magicEQ.halfWidthPercent)});
    items.push_back({"magicEqWidgetWidth", std::to_string(magicEQ.widgetWidth)});
    // Keep old settings files self-healing: persisted channel solo should not
    // make the next launch start in a solo state.
    items.push_back({"channelSolo", "0"});

    // Click protection (fade in/out)
    items.push_back({"fadeInOutEnabled", state.settings.fadeInOutEnabled ? "1" : "0"});
    items.push_back({"fadeInOutMs", std::to_string(state.settings.fadeInOutMs)});

    // Waveform visualization options
    items.push_back({"waveformSpectralColorEnabled",
        state.waveformColorMode == WaveformColorMode::FrequencyColored ? "1" : "0"});
    items.push_back({"waveformPaletteStart", std::to_string(state.waveformPalette.start)});
    items.push_back({"waveformPaletteEnd", std::to_string(state.waveformPalette.end)});
    items.push_back({"waveformPaletteSteps", std::to_string(state.waveformPalette.steps)});
    items.push_back({"showLoudnessMeter", state.showLoudnessMeter ? "1" : "0"});
    items.push_back({"showSpectrogram", state.showSpectrogram ? "1" : "0"});
    items.push_back({"showLoudnessOverlay", state.showLoudnessOverlay ? "1" : "0"});
    items.push_back({"spectrogramBlend", std::to_string(state.spectrogramBlend)});
    items.push_back({"spectrogramFFTSize", std::to_string(state.spectrogramFFTSize)});
    items.push_back({"spectrogramSplit", state.spectrogramSplit ? "1" : "0"});
    items.push_back({"scanWorkerThreads", std::to_string(state.scanWorkerThreads)});
    items.push_back({"spectrogramReadablePresetVersion", std::to_string(GetReadableSpectrogramPresetVersion())});

    // File type visibility filters
    items.push_back({"showWAV", state.showWAV ? "1" : "0"});
    items.push_back({"showMP3", state.showMP3 ? "1" : "0"});
    items.push_back({"showFLAC", state.showFLAC ? "1" : "0"});
    items.push_back({"showOGG", state.showOGG ? "1" : "0"});
    items.push_back({"showAIFF", state.showAIFF ? "1" : "0"});
    items.push_back({"showM4A", state.showM4A ? "1" : "0"});
    items.push_back({"showWMA", state.showWMA ? "1" : "0"});
    items.push_back({"showOther", state.showOther ? "1" : "0"});
    items.push_back({"showLosslessWavPack", state.showLosslessWavPack ? "1" : "0"});
    items.push_back({"showClipPackage", state.showClipPackage ? "1" : "0"});
    items.push_back({"showWV", state.showWv ? "1" : "0"});

    // Personal preferences
    items.push_back({"userName", state.settings.userName});
    items.push_back({"hasCustomAvatar", state.settings.hasCustomAvatar ? "1" : "0"});
    items.push_back({"diceBearAvatarIndex", std::to_string(state.settings.diceBearAvatarIndex)});
    items.push_back({"defaultExportPath", state.settings.defaultExportPath});
    items.push_back({"defaultTransferFolderStrategy", std::to_string(state.settings.defaultTransferFolderStrategy)});
    items.push_back({"defaultTransferFileType", std::to_string(state.settings.defaultTransferFileType)});
    items.push_back({"defaultTransferExistingBehavior", std::to_string(state.settings.defaultTransferExistingBehavior)});
    items.push_back({"defaultTransferUseSourceFormat", state.settings.defaultTransferUseSourceFormat ? "1" : "0"});
    items.push_back({"defaultTransferEmbedMetadata", state.settings.defaultTransferEmbedMetadata ? "1" : "0"});
    items.push_back({"namingPattern", state.settings.namingPattern});
    items.push_back({"namingPresetName", state.settings.namingPresetName});
    items.push_back({"namingCustomPresetCount", std::to_string(state.settings.namingCustomPresets.size())});
    for (int i = 0; i < (int)state.settings.namingCustomPresets.size(); ++i) {
        const std::string prefix = "namingPreset" + std::to_string(i) + "_";
        const NamingPreset& preset = state.settings.namingCustomPresets[(size_t)i];
        items.push_back({prefix + "name", preset.name});
        items.push_back({prefix + "pattern", preset.pattern});
        items.push_back({prefix + "maxLength", std::to_string(preset.maxLength)});
        items.push_back({prefix + "description", preset.description});
    }
    g_siliconFlowApiKeyStorageError.clear();
    (void)ProtectSettingsValue(std::string());
    items.push_back({"aiAutoSaveTranscription", state.settings.aiAutoSaveTranscription ? "1" : "0"});
    items.push_back({"loudnessNormEnabled", state.settings.loudnessNormEnabled ? "1" : "0"});
    items.push_back({"loudnessNormTargetLUFS", std::to_string(state.settings.loudnessNormTargetLUFS)});

    // 多声道路由 (F-033)
    items.push_back({"monitorLayout", std::to_string(state.settings.monitorLayout)});
    items.push_back({"downmixMode", std::to_string(state.settings.downmixMode)});
    items.push_back({"binauralMonitor", state.settings.binauralMonitor ? "1" : "0"});
    items.push_back({"downmixCenterDb", std::to_string(state.settings.downmixCenterDb)});
    items.push_back({"downmixSurroundDb", std::to_string(state.settings.downmixSurroundDb)});

    items.push_back({"rememberLastFolder", state.settings.rememberLastFolder ? "1" : "0"});
    items.push_back({"showWelcomeOnStartup", state.settings.showWelcomeOnStartup ? "1" : "0"});
    items.push_back({"searchRealtime", state.settings.searchRealtime ? "1" : "0"});
    items.push_back({"autoRenameTabBySearch", state.settings.autoRenameTabBySearch ? "1" : "0"}); // 保存自动重命名
    // [已移除 WebUI]
    items.push_back({"closeButtonAction", std::to_string(state.settings.closeButtonAction)});
    items.push_back({"suggestSourceMode", std::to_string(state.settings.suggestSourceMode)});
    items.push_back({"trayMinimizeHintShown", state.settings.trayMinimizeHintShown ? "1" : "0"});
    items.push_back({"defaultPlayerPrompted", state.settings.defaultPlayerPrompted ? "1" : "0"});
    items.push_back({"suppressConfirmDialogs", state.settings.suppressConfirmDialogs ? "1" : "0"});
    items.push_back({"defaultVolume", std::to_string(state.settings.defaultVolume)});
    items.push_back({"defaultPitch", std::to_string(state.settings.defaultPitch)});
    items.push_back({"pitchRange", std::to_string(state.settings.pitchRange)});
    items.push_back({"skipLeadingSilence", state.settings.skipLeadingSilence ? "1" : "0"});
    items.push_back({"silenceThresholdDb", std::to_string(state.settings.silenceThresholdDb)});
    items.push_back({"silencePrerollMs", "0"});
    items.push_back({"stopPlaybackOnScan", state.settings.stopPlaybackOnScan ? "1" : "0"});
    items.push_back({"autoReconcileOnStartup", state.settings.autoReconcileOnStartup ? "1" : "0"});
    items.push_back({"stopCacheOnMouseMove", state.settings.stopCacheOnMouseMove ? "1" : "0"});
    items.push_back({"dragCursorStyle", std::to_string(state.dragCursorStyle)});

    // Global hotkey: show manager
    items.push_back({"enableShowManagerHotkey", state.settings.enableShowManagerHotkey ? "1" : "0"});
    items.push_back({"showManagerHotkeyKey", std::to_string((int)state.settings.showManagerHotkey.key)});
    items.push_back({"showManagerHotkeyCtrl", state.settings.showManagerHotkey.ctrl ? "1" : "0"});
    items.push_back({"showManagerHotkeyShift", state.settings.showManagerHotkey.shift ? "1" : "0"});
    items.push_back({"showManagerHotkeyAlt", state.settings.showManagerHotkey.alt ? "1" : "0"});

    // Database path / recent databases
    items.push_back({"currentDbPath", state.currentDbPathUtf8});
    const int kMaxRecent = 10;
    int count = (int)std::min((size_t)kMaxRecent, state.recentDbPathsUtf8.size());
    items.push_back({"recentDbCount", std::to_string(count)});
    for (int i = 0; i < count; ++i) {
        items.push_back({"recentDb" + std::to_string(i), state.recentDbPathsUtf8[(size_t)i]});
    }

    // Tab system
    items.push_back({"tabCount", std::to_string(state.listTabs.size())});
    items.push_back({"activeTabIndex", std::to_string(state.activeTabIndex)});
    items.push_back({"nextTabId", std::to_string(state.nextTabId)});
    for (size_t i = 0; i < state.listTabs.size(); i++) {
        const ListTab& tab = state.listTabs[i];
        std::string prefix = "tab" + std::to_string(i) + "_";
        items.push_back({prefix + "id", std::to_string(tab.id)});
        items.push_back({prefix + "name", sanitizeSavedTabName(tab)});
        items.push_back({prefix + "viewMode", std::to_string((int)tab.viewMode)});
        items.push_back({prefix + "browserScope", std::to_string(tab.browserScope)});
        items.push_back({prefix + "folderFilterActive", tab.folderFilterActive ? "1" : "0"});
        items.push_back({prefix + "selectedFolderPath", tab.selectedFolderPath});
        items.push_back({prefix + "coverFilterActive", tab.coverFilterActive ? "1" : "0"});
        items.push_back({prefix + "coverFilterPath", tab.coverFilterPath});
        items.push_back({prefix + "coverFilterIndex", std::to_string(tab.coverFilterIndex)});
        items.push_back({prefix + "findSameFilenameQuery", tab.findSameFilenameQuery});
        items.push_back({prefix + "findSameFilenameActive", tab.findSameFilenameActive ? "1" : "0"});
        items.push_back({prefix + "selectedPlaylistId", std::to_string(tab.selectedPlaylistId)});
        items.push_back({prefix + "playlistAggregatedView", tab.playlistAggregatedView ? "1" : "0"});
        items.push_back({prefix + "tabColor", std::to_string(tab.tabColor)});
    }

    // Tab presets (F-033)
    {
        const int pCount = (int)std::min<size_t>((size_t)AppState::kMaxTabPresets, state.tabPresets.size());
        items.push_back({"tabPresetCount", std::to_string(pCount)});
        for (int pi = 0; pi < pCount; ++pi) {
            const TabPreset& p = state.tabPresets[(size_t)pi];
            std::string pp = "tabPreset" + std::to_string(pi) + "_";
            items.push_back({pp + "name", p.name});
            items.push_back({pp + "activeIndex", std::to_string(p.activeIndex)});
            items.push_back({pp + "createdAt", std::to_string(p.createdAt)});
            items.push_back({pp + "pinned", p.pinned ? "1" : "0"});
            const int tCount = (int)std::min<size_t>((size_t)AppState::kMaxTabsPerPreset, p.tabs.size());
            items.push_back({pp + "tabCount", std::to_string(tCount)});
            for (int ti = 0; ti < tCount; ++ti) {
                const auto& e = p.tabs[(size_t)ti];
                std::string tp = pp + "tab" + std::to_string(ti) + "_";
                items.push_back({tp + "name", e.name});
                items.push_back({tp + "viewMode", std::to_string(e.viewMode)});
                items.push_back({tp + "browserScope", std::to_string(e.browserScope)});
                items.push_back({tp + "searchBuffer", e.searchBuffer});
                items.push_back({tp + "selectedFolderPath", e.selectedFolderPath});
                items.push_back({tp + "folderFilterActive", e.folderFilterActive ? "1" : "0"});
                items.push_back({tp + "coverFilterActive", e.coverFilterActive ? "1" : "0"});
                items.push_back({tp + "coverFilterPath", e.coverFilterPath});
                items.push_back({tp + "coverFilterIndex", std::to_string(e.coverFilterIndex)});
                items.push_back({tp + "findSameFilenameQuery", e.findSameFilenameQuery});
                items.push_back({tp + "findSameFilenameActive", e.findSameFilenameActive ? "1" : "0"});
                items.push_back({tp + "selectedPlaylistId", std::to_string(e.selectedPlaylistId)});
                items.push_back({tp + "tabColor", std::to_string(e.tabColor)});
            }
        }
    }

    // Saved searches
    {
        const int count = (int)std::min<size_t>((size_t)AppState::kMaxSavedSearches, state.savedSearches.size());
        items.push_back({"savedSearchCount", std::to_string(count)});
        for (int i = 0; i < count; ++i) {
            const auto& e = state.savedSearches[(size_t)i];
            std::string prefix = "savedSearch" + std::to_string(i) + "_";
            items.push_back({prefix + "name", e.name});
            items.push_back({prefix + "createdAt", std::to_string(e.createdAt)});
            items.push_back({prefix + "lastUsed", std::to_string(e.lastUsed)});
            items.push_back({prefix + "pinned", e.pinned ? "1" : "0"});
            items.push_back({prefix + "viewMode", std::to_string((int)e.snapshot.viewMode)});
            items.push_back({prefix + "browserScope", std::to_string(e.snapshot.browserScope)});
            items.push_back({prefix + "folderFilterActive", e.snapshot.folderFilterActive ? "1" : "0"});
            items.push_back({prefix + "selectedFolderPath", e.snapshot.selectedFolderPath});
            items.push_back({prefix + "coverFilterActive", e.snapshot.coverFilterActive ? "1" : "0"});
            items.push_back({prefix + "coverFilterPath", e.snapshot.coverFilterPath});
            items.push_back({prefix + "coverFilterIndex", std::to_string(e.snapshot.coverFilterIndex)});
            items.push_back({prefix + "searchText", e.snapshot.searchText});
            items.push_back({prefix + "selectedPlaylistId", std::to_string(e.snapshot.selectedPlaylistId)});
            items.push_back({prefix + "findSameFilenameActive", e.snapshot.findSameFilenameActive ? "1" : "0"});
            items.push_back({prefix + "findSameFilenameQuery", e.snapshot.findSameFilenameQuery});
        }
    }

    // Save custom shortcuts
    for (int i = 0; i < SHORTCUT_COUNT; i++) {
        if (g_shortcuts[i].customKey.key != ImGuiKey_None) {
            std::string prefix = "shortcut" + std::to_string(PersistedShortcutIndex(g_shortcuts[i].action)) + "_";
            items.push_back({prefix + "key", std::to_string((int)g_shortcuts[i].customKey.key)});
            items.push_back({prefix + "ctrl", g_shortcuts[i].customKey.ctrl ? "1" : "0"});
            items.push_back({prefix + "shift", g_shortcuts[i].customKey.shift ? "1" : "0"});
            items.push_back({prefix + "alt", g_shortcuts[i].customKey.alt ? "1" : "0"});
        }
    }

    // Save folder shortcuts.
    {
        const int count = (int)std::min<size_t>(100, state.folderShortcuts.size());
        items.push_back({"folderShortcutCount", std::to_string(count)});
        for (int i = 0; i < count; ++i) {
            const auto& sc = state.folderShortcuts[(size_t)i];
            std::string prefix = "folderShortcut" + std::to_string(i) + "_";
            items.push_back({prefix + "name", sc.name});
            items.push_back({prefix + "path", sc.path});
            items.push_back({prefix + "openInBrowser", sc.openInBrowser ? "1" : "0"});
        }
    }

    // F-034: Column view presets
    items.push_back({"columnPresetCount",  std::to_string(state.columnPresets.size())});
    items.push_back({"activeColumnPreset", std::to_string(state.activeColumnPreset)});
    for (int i = 0; i < (int)state.columnPresets.size(); ++i) {
        std::string p = "cp" + std::to_string(i) + "_";
        const auto& cp = state.columnPresets[i];
        items.push_back({p + "name",    cp.name});
        items.push_back({p + "meter",   cp.showMeter ? "1" : "0"});
        items.push_back({p + "builtIn", cp.builtIn   ? "1" : "0"});
        for (int c = 0; c < kColumnViewPresetFieldCount; ++c)
            items.push_back({p + "col" + std::to_string(c), cp.col[c] ? "1" : "0"});
    }

    items.push_back({"coverWallIntegratedMode", state.settings.coverWallIntegratedMode ? "1" : "0"});

    const bool settingsFileSaved = SaveAppSettingsKeyValueFile(g_appSettingsPathUtf8, items);

    // F-034 S3: persist Send-to-Wwise transfer config alongside settings.ini.
    // Errors here only warrant a log line — losing the JSON on save just
    // reverts the user to the last successfully-saved copy, not a crash.
    std::string wwiseSaveErr;
    aura::wwise::saveActiveTransferConfig(g_appSettingsPathUtf8, &wwiseSaveErr);
    return settingsFileSaved;
}

void SaveAppSettings(const AppState& state) {
    (void)TrySaveAppSettings(state);
}
