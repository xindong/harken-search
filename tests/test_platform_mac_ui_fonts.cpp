#include "AppState.h"
#include "WindowsMain.h"
#include "imgui_internal.h"
#include "../thirdparty/lucide/IconsLucide.h"

#include <cstdio>

namespace {

bool menuChrome = false;

bool Check(bool passed, const char* label) {
    std::printf("%s: %s\n", label, passed ? "PASS" : "FAIL");
    return passed;
}

bool HasGlyph(ImFont* font, ImWchar codepoint) {
    return font && font->GetFontBaked(font->LegacySize)->FindGlyphNoFallback(codepoint);
}

bool HasCaptionGlyphs(ImFont* font) {
    const char* const icons[] = {ICON_LC_MINUS, ICON_LC_STOP, ICON_LC_COPY, ICON_LC_X};
    for (const char* icon : icons) {
        unsigned int codepoint = 0;
        ImTextCharFromUtf8(&codepoint, icon, nullptr);
        if (!HasGlyph(font, static_cast<ImWchar>(codepoint))) {
            return false;
        }
    }
    return true;
}

}

bool InMenuChromeScope() {
    return menuChrome;
}

int main() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640, 480);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    LoadChineseFont(io, kChromeFontPx, 24.0f, 19.0f);
    ImGui::NewFrame();

    auto* chrome = GetUIFontRegular();
    auto* reading = GetMenuUIFont();
    auto* list = GetUIListFont();
    bool passed = Check(chrome && chrome == io.FontDefault &&
                        chrome->LegacySize == kChromeFontPx, "chrome is the default face");
    passed &= Check(HasCaptionGlyphs(chrome), "chrome has all four standalone window caption glyphs");
    passed &= Check(reading && list && reading != chrome && list != reading &&
                    reading->LegacySize == 24.0f && list->LegacySize == 19.0f,
                    "reading and list keep independent sizes");
    passed &= Check(HasGlyph(chrome, 'A') && HasGlyph(reading, 0x98CE) &&
                    HasGlyph(list, 0x58F0), "Latin and simplified Chinese glyphs exist");
    constexpr unsigned japaneseSurnameGlyph = 0x20BB7;
    constexpr auto filenameGlyph = static_cast<ImWchar>(japaneseSurnameGlyph);
    passed &= Check(filenameGlyph == japaneseSurnameGlyph &&
                    HasGlyph(chrome, filenameGlyph) && HasGlyph(reading, filenameGlyph) &&
                    HasGlyph(list, filenameGlyph) && HasGlyph(GetUIListEmphasis(), filenameGlyph),
                    "supplementary CJK filename glyph does not fall back to a replacement");
    passed &= Check(HasGlyph(list, 0x3042) && HasGlyph(list, 0x30AB) &&
                    HasGlyph(list, 'A') && HasGlyph(list, '9'),
                    "the list retains hiragana, katakana, Latin and digit glyphs");
    constexpr unsigned japaneseVerbGlyph = 0x20B9F;
    constexpr auto supplementaryVerb = static_cast<ImWchar>(japaneseVerbGlyph);
    passed &= Check(supplementaryVerb == japaneseVerbGlyph &&
                    HasGlyph(list, supplementaryVerb) && HasGlyph(GetUIListEmphasis(), supplementaryVerb),
                    "U+20B9F is available in regular and selected rows");
    passed &= Check(GetUIFontEmphasis() != chrome && GetUIFontMono() != chrome &&
                    HasGlyph(GetUIListEmphasis(), 0x58F0) && HasGlyph(GetUIListMono(), '9') &&
                    GetUIWaveformTimecodeFont() && GetUIWaveformTimecodeFont() != GetUIFontMono() &&
                    GetUIMeterFont() && GetUIMeterFont()->LegacySize == 10.0f,
                    "emphasis, numeric, waveform and meter draw with their own faces");
    passed &= Check(GetMenuFontSizePx() == 21.0f && GetMenuUIFontEmphasis() != reading,
                    "menu scales with reading size");
    {
        ReadingTextScope readingScope;
        passed &= Check(GetUIFontRegular() == reading && ImGui::GetFont() == reading,
                        "reading scope selects and pushes reading font");
        {
            ChromeTextScope chromeScope;
            passed &= Check(GetUIFontRegular() == chrome && ImGui::GetFont() == chrome,
                            "nested chrome scope selects and pushes chrome font");
        }
        passed &= Check(GetUIFontRegular() == reading && ImGui::GetFont() == reading,
                        "chrome exit restores reading face");
    }
    {
        MenuTextScope menuScope;
        menuChrome = true;
        {
            ChromeTextScope chromeScope;
            passed &= Check(ImGui::GetFont() == reading && ImGui::GetFontSize() == 21.0f,
                            "menu chrome keeps the scoped menu font size");
        }
        menuChrome = false;
    }
    passed &= Check(GetUIFontRegular() == chrome && ImGui::GetFont() == chrome,
                    "outer scope restores default face");
    ImGui::EndFrame();
    io.Fonts->Clear();
    LoadChineseFont(io, kChromeFontPx, kDefaultReadingFontPx, kDefaultListFontPx);
    passed &= Check(GetUIFontRegular() == io.FontDefault && GetMenuFontSizePx() == 16.0f &&
                    GetUIListFont() && GetUIListFont()->LegacySize == kDefaultListFontPx,
                    "atlas rebuild restores default size and role bindings");
    ImGui::NewFrame();
    passed &= Check(HasCaptionGlyphs(GetUIFontRegular()), "atlas rebuild preserves window caption glyphs");
    passed &= Check(HasGlyph(GetUIFontRegular(), 0x98CE) && HasGlyph(GetMenuUIFont(), 0x3042) &&
                    HasGlyph(GetUIListFont(), filenameGlyph) && HasGlyph(GetUIListEmphasis(), supplementaryVerb) &&
                    HasGlyph(GetUIListFont(), 'A') && HasGlyph(GetUIListFont(), '9'),
                    "atlas rebuild preserves Chinese, Japanese, Latin and digit glyphs");
    ImGui::EndFrame();
    ImGui::DestroyContext();
    return passed ? 0 : 1;
}
