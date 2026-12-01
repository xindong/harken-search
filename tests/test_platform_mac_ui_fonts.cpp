#include "AppState.h"
#include "WindowsMain.h"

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
    passed &= Check(reading && list && reading != chrome && list != reading &&
                    reading->LegacySize == 24.0f && list->LegacySize == 19.0f,
                    "reading and list keep independent sizes");
    passed &= Check(HasGlyph(chrome, 'A') && HasGlyph(reading, 0x98CE) &&
                    HasGlyph(list, 0x58F0), "Latin and simplified Chinese glyphs exist");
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
    ImGui::DestroyContext();
    return passed ? 0 : 1;
}
