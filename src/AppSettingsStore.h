#pragma once

// 设置读写：settings.ini 的解析、读入、保存，以及内置列视图预设。
// LoadAppSettings、TrySaveAppSettings、SaveAppSettings、LoadAudioSettingsEarly、PushRecentDbPath
// 的声明仍在 WindowsMain.h，实现在 AppSettingsStore.cpp。只在 UI 线程调用，不保存传入的 AppState。

#include "AppState.h"

#include <string>
#include <string_view>
#include <unordered_map>

// PRODUCTION: must be true — disabling removes LUFS column, loudness meter,
//             and all related UI controls from settings and view menus
static constexpr bool kEnableLufsUiAndDetection = true;

// 修复旧版本写坏的标签名；修不好时返回空串，由调用方换成默认名
std::string SanitizeTabNameFromSettings(const std::string& rawValue);

// 面板布局（显示、停靠、浮动位置）的读入；内置面板和插件面板共用同一套字段名
void LoadPanelState(std::unordered_map<std::string, std::string>& kv, const std::string& prefix, PanelState& p);
std::string PluginPanelKey(const PluginPanel& panel);

// 按模块名找插件面板；没有时返回空指针。指针只在 state.pluginPanels 不变时有效
PluginPanel* FindPluginPanel(AppState& state, std::string_view module);

// 填入 4 个内置列视图预设
void InitDefaultColumnPresets(AppState& state);

// 以下仍定义在 main.cpp，设置读写要用
extern bool g_miniWaveformRmsBodyStyle;
extern std::string g_siliconFlowApiKeyStorageError;
bool CanUseMusicMode();
bool IsLegacyAuroOwnedDatabasePathUtf8(const std::string& pathUtf8);
std::string ResolveCanonicalHarkenSearchDatabasePathUtf8(const std::string& pathUtf8);
namespace harken::settings { bool ShouldOpenHarkenSearchGalleryFromEnv(); }
