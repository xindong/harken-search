#pragma once

#include "ThemeScheduleClock.h"

namespace harken::theme_schedule {

template<class Settings, class ManualAppearance, class Persist, class Apply>
bool PersistModeChange(Settings& settings, Mode mode, const std::optional<ManualAppearance>& manual,
                       Persist persist, Apply apply) {
    const auto previousMode = settings.themeScheduleMode;
    if (mode == previousMode) return true;

    // The writer must see the new mode and the remembered manual appearance,
    // while the runtime transition runs only after a successful write.
    const auto theme = settings.theme;
    const auto useCustomColors = settings.useCustomColors;
    settings.themeScheduleMode = mode;
    if (manual && mode == Mode::Off) {
        settings.theme = manual->theme;
        settings.useCustomColors = manual->useCustomColors;
    }
    const bool saved = persist();
    settings.theme = theme;
    settings.useCustomColors = useCustomColors;
    settings.themeScheduleMode = previousMode;
    if (!saved) return false;
    apply();
    return true;
}

} // namespace harken::theme_schedule
