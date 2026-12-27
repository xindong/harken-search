#include "AppState.h"
#include "BundledUiFonts.h"
#include <cstring>
#include "WindowsMain.h"
#include "imgui_internal.h"
#include "ui/TextInk.h"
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

bool HasColoredEmoji(ImFont* font, ImWchar codepoint) {
    const auto* glyph = font->GetFontBaked(font->LegacySize)->FindGlyphNoFallback(codepoint);
    if (!glyph || !glyph->Visible || !glyph->Colored || glyph->AdvanceX <= 0) return false;
    auto* atlas = font->OwnerAtlas;
    const auto* rect = ImFontAtlasPackGetRect(atlas, glyph->PackId);
    if (!rect || atlas->TexData->Format != ImTextureFormat_RGBA32) return false;
    for (int y = 0; y < rect->h; ++y) {
        for (int x = 0; x < rect->w; ++x) {
            const auto* pixel = static_cast<const unsigned char*>(atlas->TexData->GetPixelsAt(rect->x + x, rect->y + y));
            if (pixel[3] > 128 && (pixel[0] != pixel[1] || pixel[1] != pixel[2])) return true;
        }
    }
    return false;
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

bool CheckLocalizedFixedHeightButtons() {
    const char* labels[] = {u8"应用##custom", "Apply##custom", u8"適用##custom",
                            u8"清除", "Clear", u8"クリア"};
    bool passed = true;
    for (int zoom : {100, 125, 150, 200}) {
        ImGui::GetStyle().FontScaleMain = zoom / 100.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Fixed height text buttons", nullptr, ImGuiWindowFlags_NoSavedSettings);
        {
            ReadingTextScope readingScope;
            ImGui::PushFont(GetUIFontRegular(), kDefaultReadingFontPx);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12, 8));
            for (const char* label : labels) {
                aura::ui::TextInk::Button(label, ImVec2(0, 24));
                const ImRect button(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                const char* end = ImGui::FindRenderedTextEnd(label);
                const auto ink = aura::ui::TextInk::Measure(label, end);
                const auto& style = ImGui::GetStyle();
                const ImVec2 origin = aura::ui::TextInk::LabelOrigin(
                    button, label, style.ButtonTextAlign, style.FramePadding);
                const ImRect text(ImVec2(origin.x + ink.minX, origin.y + ink.minY),
                                  ImVec2(origin.x + ink.maxX, origin.y + ink.maxY));
                const float height = ImGui::GetTextLineHeight() + 2 * style.FramePadding.y;
                const bool fits = button.GetHeight() >= height && ink.visible && button.Contains(text);
                if (!fits) {
                    std::printf("FAIL: %.*s at %d%%: button height %.1f, padded line %.1f\n",
                                static_cast<int>(end - label), label, zoom, button.GetHeight(), height);
                    passed = false;
                }
            }
            ImGui::PopStyleVar();
            ImGui::PopFont();
        }
        ImGui::End();
        ImGui::Render();
    }
    return Check(passed, "fixed height buttons fit localized reading text and padding at 100-200 percent");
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
    for (auto* face : {chrome, reading, list, GetUIFontEmphasis(),
                       GetMenuUIFontEmphasis(), GetUIListEmphasis()}) {
        passed &= Check(HasColoredEmoji(face, 0x1F3B5) && HasColoredEmoji(face, 0x1F4A5),
                        "supplementary emoji has colored pixels in the atlas");
        passed &= Check(HasGlyph(face, 0x1D11E), "supplementary musical symbol has a glyph");
    }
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
    passed &= Check(HasColoredEmoji(GetUIListFont(), 0x1F4A5) && HasGlyph(GetUIListEmphasis(), 0x1D11E),
                    "atlas rebuild preserves emoji and supplementary symbols");
    ImGui::EndFrame();
    passed &= CheckLocalizedFixedHeightButtons();

    // Use the real bundled files. Check the selected glyph source, not just
    // whether a fallback happened to contain the same codepoint.
    io.Fonts->Clear();
    LoadUiFonts(io, kChromeFontPx, 20, 24, {true, true, true});
    ImGui::NewFrame();
    auto from = [](ImFont* face, ImWchar cp, const char* name) {
        const auto* glyph = face->GetFontBaked(face->LegacySize)->FindGlyphNoFallback(cp);
        return glyph && glyph->SourceIdx < face->Sources.Size &&
               std::strcmp(face->Sources[glyph->SourceIdx]->Name, name) == 0;
    };
    for (auto* face : {GetUIFontRegular(), GetMenuUIFont(), GetUIListFont(), GetUIListEmphasis(), GetUIListMono()}) {
        passed &= Check(from(face, 'A', "Inter.ttf") && from(face, '5', "JetBrainsMono-Regular.ttf") &&
                        from(face, 0x98CE, "SourceHanSansSC-Regular.otf"), "preferred font owns its script");
    }
    passed &= Check(GetMenuUIFont()->LegacySize == 20 && GetUIListFont()->LegacySize == 24 &&
                    HasCaptionGlyphs(GetUIFontRegular()) && HasColoredEmoji(GetUIListFont(), 0x1F4A5) &&
                    HasGlyph(GetUIListFont(), filenameGlyph), "bundled choices preserve roles and fallbacks");
    ImGui::EndFrame();
    io.Fonts->Clear();
    LoadUiFonts(io, kChromeFontPx, 18, 18, {});
    ImGui::NewFrame();
    passed &= Check(GetUIListFont()->LegacySize == 18 && GetMenuUIFont()->LegacySize == 18 &&
                    !from(GetUIListFont(), 'A', "Inter.ttf") && HasGlyph(GetUIListFont(), 'A'),
                    "reverting the draft restores native faces and both sizes");
    ImGui::EndFrame();
    ImGui::DestroyContext();
    return passed ? 0 : 1;
}
