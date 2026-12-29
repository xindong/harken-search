#include "ThemeSchedule.h"
#include "ThemeSchedulePaletteCodec.h"
#include "BuiltinThemeScheme.h"
#include "AppState.h"
#include "HarkenSearchWidgets.h"
#include "ThemeModuleColors.h"
#include "Localization.h"
#include "WindowsMain.h"
#include "imgui.h"
#include <algorithm>
#include <array>
#include <cstdio>

namespace harken::theme_schedule {
namespace {
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
ImVec4 g_autoToggleBounds;
QaSettingsObservation g_ui;
#endif
struct Preset {
    AppTheme theme;
    LStr label;
    ThemeColorScheme scheme;
};
}
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
ImVec4 QaAutoToggleBounds() { return g_autoToggleBounds; }
const QaSettingsObservation& QaSettingsUi() { return g_ui; }
#endif

}
