#pragma once
#include "ThemeScheduleClock.h"
#include "Theme.h"
#include "BuildConfig.h"
#include <functional>
#include <string>
#include <vector>
struct AppState;
enum class AppTheme;

namespace harken::theme_schedule {
struct ManualAppearance {
    AppTheme theme;
    bool useCustomColors;
};
// All runtime calls are UI-thread only. Initialize reads two independent files
// beside the settings file; Tick never performs disk IO.
void Initialize(const std::string& settingsFileUtf8);
bool Ready();
bool ControlsTheme(const AppState& state);
std::optional<ManualAppearance> ManualAppearanceForSettings(const AppState& state);
void SetMode(AppState& state, Mode mode);
bool TrySetMode(AppState& state, Mode mode, const std::function<bool()>& persistSettings);
void OnManualThemeSelected(AppState& state);
bool TrySaveImportedAppearance(AppState& state, const std::string& name,
                               const std::function<bool()>& persistSettings);
std::optional<Period> SelectedPeriod(const AppState& state);
void Tick(AppState& state, bool force = false);
void Invalidate();
Period CurrentPeriod();
const ThemeColorScheme& Palette(Period period);
const std::string& LoadWarning(Period period);
const std::string& ImportedThemeName(Period period);
bool SavePalette(Period period, const ThemeColorScheme& scheme, std::string& error,
                 const std::string& importedTheme = {});
// Returns whether the caller should draw its existing ordinary-theme controls.
bool RenderSettings(AppState& state);
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
bool SetQaClock(int minuteOfDay); // -1 returns to the actual local clock.
ImVec4 QaAutoToggleBounds(); // Observed screen coordinates from the actual settings checkbox.
struct QaSettingsObservation {
    int frame = 0;
    ImVec4 cards[2]{}, editButtons[2]{}, otherThemes{}, clip{};
    bool selected[2]{}, otherThemesExpanded = false;
    bool autoCheckbox = false;
    ImVec4 selectorButtons[2]{};
    int selectorPresets[2] = {7, 7};
    struct PresetOption { int period; int theme; ImVec4 bounds; };
    std::vector<PresetOption> presetOptions;
    struct Stock { int theme; ImVec4 bounds; };
    std::vector<Stock> stock;
};
const QaSettingsObservation& QaSettingsUi();
void QaRecordStock(int theme);
#endif
}
