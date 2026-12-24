#include "ThemeScheduleClock.h"
#include "ThemeScheduleModePersistence.h"

#include <array>
#include <cstdio>
#include <optional>

using harken::theme_schedule::ApplyInput;
using harken::theme_schedule::Period;
using harken::theme_schedule::PeriodAtLocalTime;
using harken::theme_schedule::ShouldApply;
using harken::theme_schedule::Mode;
using harken::theme_schedule::ResolvePeriod;
using harken::theme_schedule::ModeAfterManualTheme;
using harken::theme_schedule::ModeFromSetting;

namespace {
int failures = 0;
void Check(bool ok, const char* name) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", name);
    }
}

void CheckImmediateModePersistence() {
    using harken::theme_schedule::PersistModeChange;
    enum class Theme { Manual, Scheduled };
    struct Appearance { Theme theme; bool useCustomColors; };
    struct Settings { Mode themeScheduleMode; Theme theme; bool useCustomColors; };
    const std::optional<Appearance> manual = Appearance{Theme::Manual, true};
    Settings settings{Mode::Automatic, Theme::Scheduled, false};
    int writes = 0;
    int applications = 0;

    auto writeOff = [&](bool succeeds) {
        ++writes;
        Check(settings.themeScheduleMode == Mode::Off, "writer sees the new off mode");
        Check(settings.theme == Theme::Manual && settings.useCustomColors,
              "turning off writes the remembered manual appearance");
        return succeeds;
    };
    auto applyOff = [&] {
        ++applications;
        Check(settings.themeScheduleMode == Mode::Automatic && settings.theme == Theme::Scheduled &&
              !settings.useCustomColors, "runtime transition starts from the unchanged live state");
        settings = {Mode::Off, Theme::Manual, true};
    };
    Check(!PersistModeChange(settings, Mode::Off, manual, [&] { return writeOff(false); }, applyOff),
          "write failure is reported");
    Check(settings.themeScheduleMode == Mode::Automatic && settings.theme == Theme::Scheduled &&
          !settings.useCustomColors && applications == 0, "write failure leaves current mode and appearance active");
    Check(PersistModeChange(settings, Mode::Off, manual, [&] { return writeOff(true); }, applyOff),
          "successful write applies the new mode");
    Check(settings.themeScheduleMode == Mode::Off && settings.theme == Theme::Manual &&
          settings.useCustomColors && writes == 2 && applications == 1, "success restores the manual theme once");
    Check(PersistModeChange(settings, Mode::Off, manual, [&] { return writeOff(true); }, applyOff) &&
          writes == 2 && applications == 1, "unchanged mode does not write or apply");

    Check(PersistModeChange(settings, Mode::Automatic, std::optional<Appearance>{}, [&] {
        Check(settings.themeScheduleMode == Mode::Automatic && settings.theme == Theme::Manual &&
              settings.useCustomColors, "turning on writes automatic mode and retains the manual theme");
        return true;
    }, [&] { settings.themeScheduleMode = Mode::Automatic; }), "automatic mode applies after a successful write");
}
}

int main() {
    CheckImmediateModePersistence();
    struct Case { int hour; int minute; Period expected; const char* name; };
    constexpr std::array<Case, 8> cases{{
        {0, 0, Period::Night, "midnight"},
        {7, 59, Period::Night, "one minute before day"},
        {8, 0, Period::Day, "day starts"},
        {12, 0, Period::Day, "noon"},
        {15, 59, Period::Day, "one minute before night"},
        {16, 0, Period::Night, "night starts"},
        {23, 59, Period::Night, "one minute before midnight"},
        {3, 15, Period::Night, "early morning"},
    }};
    for (const Case& c : cases) {
        Check(PeriodAtLocalTime(c.hour, c.minute) == c.expected, c.name);
    }
    Check(!PeriodAtLocalTime(-1, 0).has_value(), "negative hour rejected");
    Check(!PeriodAtLocalTime(24, 0).has_value(), "hour 24 rejected");
    Check(!PeriodAtLocalTime(8, 60).has_value(), "minute 60 rejected");
    Check(!PeriodAtLocalTime(8, -1).has_value(), "negative minute rejected");

    for (const auto& c : cases) {
        const auto clock = PeriodAtLocalTime(c.hour, c.minute);
        Check(ResolvePeriod(Mode::Automatic, clock) == c.expected, "automatic follows clock");
        Check(ResolvePeriod(Mode::FixedDay, clock) == Period::Day, "fixed day ignores clock");
        Check(ResolvePeriod(Mode::FixedNight, clock) == Period::Night, "fixed night ignores clock");
        Check(!ResolvePeriod(Mode::Off, clock), "off never overrides manual theme");
    }
    Check(ResolvePeriod(Mode::FixedDay, std::nullopt) == Period::Day, "fixed day works without clock");
    Check(ResolvePeriod(Mode::FixedNight, std::nullopt) == Period::Night, "fixed night works without clock");
    Check(!ResolvePeriod(Mode::Automatic, std::nullopt), "invalid clock does not change automatic palette");
    Check(ModeAfterManualTheme(Mode::Automatic) == Mode::Automatic, "automatic restores after manual selection");
    for (auto mode : {Mode::Off, Mode::FixedDay, Mode::FixedNight}) {
        Check(ModeAfterManualTheme(mode) == Mode::Off, "manual selection replaces fixed palette when automatic is off");
    }
    for (auto mode : {Mode::Off, Mode::Automatic}) {
        Check(ModeFromSetting(static_cast<int>(mode)) == mode, "saved visible mode round trips");
    }
    Check(ModeFromSetting(static_cast<int>(Mode::FixedDay)) == Mode::Off &&
          ModeFromSetting(static_cast<int>(Mode::FixedNight)) == Mode::Off,
          "legacy unchecked fixed modes load as off");
    Check(ModeFromSetting(-1) == Mode::Off && ModeFromSetting(4) == Mode::Off, "invalid saved mode does not force theme");

    Check(ShouldApply({Period::Day, std::nullopt, false, false, false}), "first application");
    Check(!ShouldApply({Period::Day, Period::Day, false, false, false}), "unchanged frame");
    Check(ShouldApply({Period::Night, Period::Day, false, false, false}), "crossing to night");
    Check(ShouldApply({Period::Day, Period::Night, false, false, false}), "clock moved back to day");
    Check(ShouldApply({Period::Day, Period::Day, true, false, false}), "manual selection restores current period");
    Check(ShouldApply({Period::Night, Period::Night, false, true, false}), "edited palette reapplies");
    Check(!ShouldApply({Period::Night, Period::Day, true, true, true}), "editor preview is not overwritten");
    Check(ShouldApply({Period::Night, Period::Day, true, true, false}), "closing editor resumes rule");

    int changes = 0;
    std::optional<Period> applied;
    for (int minuteOfDay = 0; minuteOfDay < 24 * 60; ++minuteOfDay) {
        const Period wanted = *PeriodAtLocalTime(minuteOfDay / 60, minuteOfDay % 60);
        if (ShouldApply({wanted, applied, false, false, false})) {
            applied = wanted;
            ++changes;
        }
    }
    Check(changes == 3, "one initial application and exactly two changes per day");
    std::printf("theme schedule clock: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
