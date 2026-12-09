#include "AppState.h"
#include "HarkenSearchIcons.h"
#include "Theme.h"
#include "WindowsMain.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

constexpr char kRegularPath[] = "/System/Library/Fonts/Supplemental/Arial.ttf";
constexpr char kEmphasisPath[] = "/System/Library/Fonts/Supplemental/Arial Bold.ttf";
constexpr char kMonoPath[] = "/System/Library/Fonts/Menlo.ttc";

struct FontFaces {
    ImFont* regular = nullptr;
    ImFont* emphasis = nullptr;
    ImFont* mono = nullptr;
};

struct FontState {
    FontFaces chrome;
    FontFaces reading;
    FontFaces list;
    ImFont* timecode = nullptr;
    ImFont* meter = nullptr;
    bool readingScope = false;
};

struct CjkSource {
    size_t size = 0;
    std::unique_ptr<void, decltype(&ImGui::MemFree)> data{nullptr, ImGui::MemFree};
};

FontState fonts;

CjkSource LoadCjkSource(const char* path) {
    CjkSource source;
    source.data.reset(ImFileLoadToMemory(path, "rb", &source.size));
    return source;
}

const CjkSource& SystemCjkSource() {
    static const CjkSource source = [] {
        auto loaded = LoadCjkSource("/System/Library/Fonts/Hiragino Sans GB.ttc");
        if (!loaded.data) {
            loaded = LoadCjkSource("/System/Library/Fonts/Supplemental/Arial Unicode.ttf");
        }
        return loaded;
    }();
    return source;
}

const CjkSource& SystemCjkExtensionSource() {
    static const auto source = LoadCjkSource("/System/Library/Fonts/STHeiti Light.ttc");
    return source;
}

ImFont* AddFace(ImFontAtlas& atlas, const char* path, float pixels, bool chinese) {
    ImFontConfig config;
    config.SizePixels = pixels;
    config.Flags |= ImFontFlags_NoLoadError;
    ImFont* face = atlas.AddFontFromFileTTF(path, pixels, &config);
    if (!face) {
        face = atlas.AddFontDefault(&config);
    }
    if (chinese) {
        config.MergeMode = true;
        config.DstFont = face;
        config.FontDataOwnedByAtlas = false;
        for (const auto* source : {&SystemCjkSource(), &SystemCjkExtensionSource()}) {
            if (source->data) {
                atlas.AddFontFromMemoryTTF(source->data.get(), static_cast<int>(source->size), pixels, &config);
            }
        }
    }
    return face;
}

FontFaces AddFaces(ImFontAtlas& atlas, float pixels) {
    auto* regular = AddFace(atlas, kRegularPath, pixels, true);
    aura::ui::MergeLucideFont(&atlas, pixels);
    return {regular, AddFace(atlas, kEmphasisPath, pixels, true),
            AddFace(atlas, kMonoPath, pixels, false)};
}

const FontFaces& ActiveFaces() {
    return fonts.readingScope ? fonts.reading : fonts.chrome;
}

}

void LoadChineseFont(ImGuiIO& io, float chromePixelSize, float readingPixelSize, float listPixelSize) {
    fonts = {};
    fonts.chrome = AddFaces(*io.Fonts, chromePixelSize);
    fonts.reading = AddFaces(*io.Fonts, readingPixelSize);
    fonts.list = AddFaces(*io.Fonts, listPixelSize);
    fonts.timecode = AddFace(*io.Fonts, kMonoPath, chromePixelSize + 1.0f, false);
    fonts.meter = AddFace(*io.Fonts, kRegularPath, 10.0f, false);
    io.FontDefault = fonts.chrome.regular;
}

ImFont* GetUIFontRegular() { return ActiveFaces().regular; }
ImFont* GetUIFontEmphasis() { return ActiveFaces().emphasis; }
ImFont* GetUIFontMono() { return ActiveFaces().mono; }
ImFont* GetUIWaveformTimecodeFont() { return fonts.timecode; }
ImFont* GetUIListFont() { return fonts.list.regular; }
ImFont* GetUIListEmphasis() { return fonts.list.emphasis; }
ImFont* GetUIListMono() { return fonts.list.mono; }
ImFont* GetUIMeterFont() { return fonts.meter; }
ImFont* GetMenuUIFont() { return fonts.reading.regular; }
ImFont* GetMenuUIFontEmphasis() { return fonts.reading.emphasis; }

float GetMenuFontSizePx() {
    const float reading = fonts.reading.regular ? fonts.reading.regular->LegacySize : kDefaultReadingFontPx;
    const float scaled = kDefaultMenuFontPx * (reading / kDefaultReadingFontPx);
    return std::clamp(std::round(scaled), static_cast<float>(kDefaultMenuFontPx),
                      static_cast<float>(kMaxReadingFontPx));
}

ReadingTextScope::ReadingTextScope() : prev(fonts.readingScope) {
    fonts.readingScope = true;
    ImGui::PushFont(GetUIFontRegular());
}

ReadingTextScope::~ReadingTextScope() {
    ImGui::PopFont();
    fonts.readingScope = prev;
}

ChromeTextScope::ChromeTextScope() : prev(fonts.readingScope) {
    fonts.readingScope = false;
    if (!InMenuChromeScope()) {
        ImGui::PushFont(GetUIFontRegular());
        pushedFont = true;
    }
}

ChromeTextScope::~ChromeTextScope() {
    if (pushedFont) ImGui::PopFont();
    fonts.readingScope = prev;
}

MenuTextScope::MenuTextScope() : prev(fonts.readingScope) {
    fonts.readingScope = true;
    ImGui::PushFont(GetMenuUIFont(), GetMenuFontSizePx());
}

MenuTextScope::~MenuTextScope() {
    ImGui::PopFont();
    fonts.readingScope = prev;
}
