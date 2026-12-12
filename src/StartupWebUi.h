#pragma once

#include "imgui.h"

#include <string>

struct AppSettings;

namespace HarkenSearch::StartupWebUi {

struct StartupThemeAccents {
    ImVec4 accentA;
    ImVec4 accentB;
    int themedParticleChance;
};

StartupThemeAccents ResolveStartupThemeAccents(const AppSettings& settings);
std::wstring BuildFlashUiWelcomeHtml(const AppSettings& settings, const std::string& userNameUtf8);
std::wstring BuildFlashUiLoadingHtml(const AppSettings& settings);
std::wstring BuildProgressScript(int loaded, int total, const std::string& message);

}
