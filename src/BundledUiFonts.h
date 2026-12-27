#pragma once
#include "AppState.h"
#include "platform/executable_path.h"
#include "platform/filesystem.h"
#include "imgui.h"
#include <cstdio>
#include <filesystem>
#include <vector>

// Both hosts add the chosen scripts first, then merge their native fallbacks.
void LoadUiFonts(ImGuiIO& io, float chromePixelSize, float readingPixelSize, float listPixelSize,
                 const UiFontFamilies& families);

namespace aura::ui {
struct BundledUiFont {
    const char* filename;
    const ImWchar* exclusions;
    std::vector<uint8_t> bytes;
    bool loaded = false;

    ImFont* Add(ImFontAtlas* atlas, float pixels, const ImFontConfig& base, bool merge) {
        if (!loaded) {
            loaded = true;
            const auto exe = Platform::GetExecutablePath();
            if (exe.status != Platform::ExecutablePathStatus::Success) return nullptr;
            const auto directory = std::filesystem::u8path(exe.pathUtf8).parent_path();
            const auto path = directory / "assets" / "fonts" / filename;
            bytes = Platform::FileSystem::ReadFileBytes(path.u8string());
        }
        if (bytes.empty()) return nullptr;
        ImFontConfig config = base;
        config.MergeMode = merge;
        config.GlyphExcludeRanges = exclusions;
        config.FontDataOwnedByAtlas = false;
        std::snprintf(config.Name, sizeof(config.Name), "%s", filename);
        return atlas->AddFontFromMemoryTTF(bytes.data(), static_cast<int>(bytes.size()), pixels, &config);
    }
};

inline ImFont* AddPreferredFonts(ImFontAtlas& atlas, float pixels, const ImFontConfig& config,
                                 const UiFontFamilies& families) {
    static const ImWchar chineseExclusions[] = {
        0x0001, 0x2E7F, 0x3040, 0x30FF, 0x3130, 0x319F, 0x31C0, 0x33FF,
        0xA000, 0xF8FF, 0xFB00, 0xFE0F, 0xFE20, 0xFE2F, 0xFE50, 0xFF00,
        0xFF61, IM_UNICODE_CODEPOINT_MAX, 0,
    };
    static const ImWchar englishExclusions[] = {
        0x0001, 0x0040, 0x005B, 0x0060, 0x007B, 0x00BF, 0x00D7, 0x00D7,
        0x00F7, 0x00F7, 0x0250, 0x02FF, 0x0370, 0x1DFF, 0x1F00, IM_UNICODE_CODEPOINT_MAX, 0,
    };
    static const ImWchar numeralExclusions[] = {0x0001, 0x002F, 0x003A, IM_UNICODE_CODEPOINT_MAX, 0};
    static BundledUiFont chinese{"SourceHanSansSC-Regular.otf", chineseExclusions};
    static BundledUiFont english{"Inter.ttf", englishExclusions};
    static BundledUiFont numerals{"JetBrainsMono-Regular.ttf", numeralExclusions};

    ImFont* font = nullptr;
    if (families.numerals)
        font = numerals.Add(&atlas, pixels, config, false);
    if (families.english) {
        if (auto* added = english.Add(&atlas, pixels, config, font != nullptr))
            font = added;
    }
    if (families.chinese) {
        if (auto* added = chinese.Add(&atlas, pixels, config, font != nullptr))
            font = added;
    }
    return font;
}
} // namespace aura::ui
