#include "AppState.h"
#include "BundledUiFonts.h"
#include "HarkenSearchIcons.h"
#include "Theme.h"
#include "WindowsMain.h"
#include "imgui_internal.h"

#include <CoreText/CoreText.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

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

CGGlyph FindEmojiGlyph(CTFontRef font, ImWchar codepoint) {
    UniChar characters[2] = {static_cast<UniChar>(codepoint), 0};
    CFIndex count = 1;
    if (codepoint > 0xFFFF) {
        const auto supplementary = codepoint - 0x10000;
        characters[0] = static_cast<UniChar>(0xD800 + (supplementary >> 10));
        characters[1] = static_cast<UniChar>(0xDC00 + (supplementary & 0x3FF));
        count = 2;
    }
    CGGlyph glyphs[2] = {};
    CTFontGetGlyphsForCharacters(font, characters, glyphs, count);
    return glyphs[0];
}

const ImFontLoader& EmojiLoader() {
    static const ImFontLoader loader = [] {
        ImFontLoader result;
        result.Name = "Apple Color Emoji";
        result.FontSrcInit = [](ImFontAtlas*, ImFontConfig* source) {
            const auto font = CTFontCreateWithName(CFSTR("AppleColorEmoji"), 16, nullptr);
            if (!font) return false;
            if ((CTFontGetSymbolicTraits(font) & kCTFontTraitColorGlyphs) == 0) {
                CFRelease(font);
                return false;
            }
            source->FontLoaderData = const_cast<void*>(static_cast<const void*>(font));
            return true;
        };
        result.FontSrcDestroy = [](ImFontAtlas*, ImFontConfig* source) {
            if (source->FontLoaderData) CFRelease(source->FontLoaderData);
            source->FontLoaderData = nullptr;
        };
        result.FontSrcContainsGlyph = [](ImFontAtlas*, ImFontConfig* source, ImWchar codepoint) {
            return FindEmojiGlyph(static_cast<CTFontRef>(source->FontLoaderData), codepoint) != 0;
        };
        result.FontBakedLoadGlyph = [](ImFontAtlas* atlas, ImFontConfig* source, ImFontBaked* baked,
                                       void*, ImWchar codepoint, ImFontGlyph* output, float* advance) {
            const auto base = static_cast<CTFontRef>(source->FontLoaderData);
            const CGGlyph glyph = FindEmojiGlyph(base, codepoint);
            if (!glyph) return false;

            const float density = baked->RasterizerDensity * source->RasterizerDensity;
            const auto font = CTFontCreateCopyWithAttributes(base, baked->Size * density, nullptr, nullptr);
            if (!font) return false;
            const auto releaseFont = std::unique_ptr<const __CTFont, decltype(&CFRelease)>(font, CFRelease);
            CGSize glyphAdvance;
            CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &glyph, &glyphAdvance, 1);
            if (advance) {
                *advance = static_cast<float>(glyphAdvance.width / density);
                return true;
            }

            const CGRect bounds = CGRectIntegral(CTFontGetBoundingRectsForGlyphs(
                font, kCTFontOrientationHorizontal, &glyph, nullptr, 1));
            if (CGRectIsEmpty(bounds) || CGRectIsInfinite(bounds)) return false;
            const int width = static_cast<int>(bounds.size.width);
            const int height = static_cast<int>(bounds.size.height);
            std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
            const auto colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            if (!colorSpace) return false;
            const auto bitmap = CGBitmapContextCreate(pixels.data(), width, height, 8, width * 4,
                colorSpace, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
            CGColorSpaceRelease(colorSpace);
            if (!bitmap) return false;
            const CGPoint origin = CGPointMake(-CGRectGetMinX(bounds), -CGRectGetMinY(bounds));
            CTFontDrawGlyphs(font, &glyph, &origin, 1, bitmap);
            CGContextRelease(bitmap);

            // Core Graphics draws premultiplied RGBA. ImGui's renderer expects straight alpha.
            for (size_t index = 0; index < pixels.size(); index += 4) {
                const unsigned alpha = pixels[index + 3];
                if (alpha == 0 || alpha == 255) continue;
                for (size_t channel = 0; channel < 3; ++channel) {
                    auto& value = pixels[index + channel];
                    value = static_cast<unsigned char>((value * 255 + alpha / 2) / alpha);
                }
            }

            const ImFontAtlasRectId packed = ImFontAtlasPackAddRect(atlas, width, height);
            if (packed == ImFontAtlasRectId_Invalid) return false;
            output->Codepoint = codepoint;
            output->AdvanceX = static_cast<float>(glyphAdvance.width / density);
            output->X0 = static_cast<float>(CGRectGetMinX(bounds) / density);
            output->X1 = output->X0 + width / density;
            output->Y0 = baked->Ascent - static_cast<float>(CGRectGetMaxY(bounds) / density);
            output->Y1 = output->Y0 + height / density;
            output->Visible = true;
            output->Colored = true;
            output->PackId = packed;
            ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, source, output,
                ImFontAtlasPackGetRect(atlas, packed), pixels.data(), ImTextureFormat_RGBA32, width * 4);
            return true;
        };
        return result;
    }();
    return loader;
}

void MergeFilenameFallbacks(ImFontAtlas& atlas, ImFont* face, float pixels) {
    ImFontConfig config;
    config.SizePixels = pixels;
    config.MergeMode = true;
    config.DstFont = face;
    config.Flags |= ImFontFlags_NoLoadError;
    config.FontLoader = &EmojiLoader();
    atlas.AddFont(&config);

    config.FontLoader = nullptr;
    atlas.AddFontFromFileTTF("/System/Library/Fonts/Apple Symbols.ttf", pixels, &config);
}

ImFont* AddFace(ImFontAtlas& atlas, const char* path, float pixels, bool chinese,
                const UiFontFamilies& families = {}) {
    ImFontConfig config;
    config.SizePixels = pixels;
    config.Flags |= ImFontFlags_NoLoadError;
    ImFont* face = aura::ui::AddPreferredFonts(atlas, pixels, config, families);
    config.MergeMode = face != nullptr;
    config.DstFont = face;
    if (auto* added = atlas.AddFontFromFileTTF(path, pixels, &config)) face = added;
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

FontFaces AddFaces(ImFontAtlas& atlas, float pixels, const UiFontFamilies& families) {
    auto* regular = AddFace(atlas, kRegularPath, pixels, true, families);
    aura::ui::MergeLucideFont(&atlas, pixels);
    MergeFilenameFallbacks(atlas, regular, pixels);
    auto* emphasis = AddFace(atlas, kEmphasisPath, pixels, true, families);
    MergeFilenameFallbacks(atlas, emphasis, pixels);
    return {regular, emphasis, AddFace(atlas, kMonoPath, pixels, false, families)};
}

const FontFaces& ActiveFaces() {
    return fonts.readingScope ? fonts.reading : fonts.chrome;
}

}

void LoadChineseFont(ImGuiIO& io, float chromePixelSize, float readingPixelSize, float listPixelSize) {
    LoadUiFonts(io, chromePixelSize, readingPixelSize, listPixelSize, {});
}

void LoadUiFonts(ImGuiIO& io, float chromePixelSize, float readingPixelSize, float listPixelSize,
                 const UiFontFamilies& families) {
    fonts = {};
    fonts.chrome = AddFaces(*io.Fonts, chromePixelSize, families);
    fonts.reading = AddFaces(*io.Fonts, readingPixelSize, families);
    fonts.list = AddFaces(*io.Fonts, listPixelSize, families);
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
