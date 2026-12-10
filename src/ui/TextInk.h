#pragma once

#include "imgui.h"
#include "imgui_internal.h"

namespace aura::ui::TextInk {

// Glyph quads include transparent padding, and a CJK em box leaves more empty
// space above the strokes than below. Centering CalcTextSize() therefore sits
// the visible strokes off the control centre. Measure the atlas pixels instead.
inline ImRect VisibleGlyphBounds(const ImFontGlyph& glyph, ImTextureData* texture) {
    ImRect bounds(ImVec2(glyph.X0, glyph.Y0), ImVec2(glyph.X1, glyph.Y1));
    if (!texture || !texture->Pixels) return bounds;
    const int left = int(ImFloor(glyph.U0 * texture->Width + .5f));
    const int top = int(ImFloor(glyph.V0 * texture->Height + .5f));
    const int right = int(ImFloor(glyph.U1 * texture->Width + .5f));
    const int bottom = int(ImFloor(glyph.V1 * texture->Height + .5f));
    if (left < 0 || top < 0 || right > texture->Width || bottom > texture->Height ||
        left >= right || top >= bottom) return bounds;
    int minX = right, minY = bottom, maxX = left - 1, maxY = top - 1;
    for (int y = top; y < bottom; ++y) for (int x = left; x < right; ++x) {
        const auto* pixel = static_cast<const unsigned char*>(texture->GetPixelsAt(x, y));
        const auto alpha = texture->Format == ImTextureFormat_Alpha8 ? pixel[0] : pixel[3];
        if (alpha) {
            minX = ImMin(minX, x); minY = ImMin(minY, y);
            maxX = ImMax(maxX, x); maxY = ImMax(maxY, y);
        }
    }
    if (minX <= maxX && minY <= maxY) {
        const float scaleX = (glyph.X1 - glyph.X0) / (right - left);
        const float scaleY = (glyph.Y1 - glyph.Y0) / (bottom - top);
        bounds.Min.x = glyph.X0 + (minX - left) * scaleX;
        bounds.Max.x = glyph.X0 + (maxX + 1 - left) * scaleX;
        bounds.Min.y = glyph.Y0 + (minY - top) * scaleY;
        bounds.Max.y = glyph.Y0 + (maxY + 1 - top) * scaleY;
    }
    return bounds;
}

struct Ink {
    float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
    bool visible = false;
};

// Ink relative to the text cursor, using the same advances as ImGui::RenderText.
inline Ink Measure(const char* begin, const char* end) {
    Ink ink;
    if (!begin || !end || begin >= end) return ink;
    ImFont* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    ImFontBaked* baked = font ? font->GetFontBaked(size) : nullptr;
    if (!baked || baked->Size <= 0.0f) return ink;
    const float scale = size / baked->Size;
    ImTextureData* texture = font->OwnerAtlas ? font->OwnerAtlas->TexData : nullptr;
    float cursorX = 0.0f, cursorY = 0.0f;
    const char* s = begin;
    while (s < end) {
        unsigned int codepoint = (unsigned char)*s;
        if (codepoint < 0x80) {
            s += 1;
        } else {
            const int consumed = ImTextCharFromUtf8(&codepoint, s, end);
            s += consumed > 0 ? consumed : 1;
        }
        if (codepoint == '\n') {
            cursorX = 0.0f;
            cursorY += size;
            continue;
        }
        if (codepoint == '\r') continue;
        const ImFontGlyph* glyph = baked->FindGlyph((ImWchar)codepoint);
        if (!glyph) continue;
        if (glyph->Visible) {
            // FindGlyph can grow the atlas and replace the texture.
            texture = font->OwnerAtlas ? font->OwnerAtlas->TexData : nullptr;
            const ImRect bounds = VisibleGlyphBounds(*glyph, texture);
            const float x0 = cursorX + bounds.Min.x * scale;
            const float y0 = cursorY + bounds.Min.y * scale;
            const float x1 = cursorX + bounds.Max.x * scale;
            const float y1 = cursorY + bounds.Max.y * scale;
            if (!ink.visible) {
                ink = {x0, y0, x1, y1, true};
            } else {
                ink.minX = ImMin(ink.minX, x0);
                ink.minY = ImMin(ink.minY, y0);
                ink.maxX = ImMax(ink.maxX, x1);
                ink.maxY = ImMax(ink.maxY, y1);
            }
        }
        cursorX += glyph->AdvanceX * scale;
    }
    return ink;
}

// align follows ButtonTextAlign: 0.5 centers that axis on the visible ink.
// A left or right edge (0 or 1) keeps ImGui's cursor so padding does not jump.
inline ImVec2 LabelOrigin(const ImRect& bounds, const char* text,
                          ImVec2 align = ImVec2(0.5f, 0.5f),
                          ImVec2 padding = ImVec2(0.0f, 0.0f)) {
    const char* end = ImGui::FindRenderedTextEnd(text);
    const ImVec2 textSize = (text && end > text) ? ImGui::CalcTextSize(text, end, false) : ImVec2(0.0f, 0.0f);
    const Ink ink = (text && end > text) ? Measure(text, end) : Ink{};
    ImRect content(ImVec2(bounds.Min.x + padding.x, bounds.Min.y + padding.y),
                   ImVec2(bounds.Max.x - padding.x, bounds.Max.y - padding.y));
    if (content.Max.x < content.Min.x) content.Max.x = content.Min.x;
    if (content.Max.y < content.Min.y) content.Max.y = content.Min.y;
    ImVec2 origin = content.Min;
    if (align.x > 0.0f)
        origin.x = ImMax(content.Min.x, content.Min.x + (content.GetWidth() - textSize.x) * align.x);
    if (align.y > 0.0f)
        origin.y = ImMax(content.Min.y, content.Min.y + (content.GetHeight() - textSize.y) * align.y);
    if (ink.visible) {
        if (align.x > 0.0f && align.x < 1.0f)
            origin.x += textSize.x * 0.5f - (ink.minX + ink.maxX) * 0.5f;
        if (align.y > 0.0f && align.y < 1.0f)
            origin.y += textSize.y * 0.5f - (ink.minY + ink.maxY) * 0.5f;
    }
    return ImVec2(ImFloor(origin.x + 0.5f), ImFloor(origin.y + 0.5f));
}

inline ImVec2 CenteredLabelPos(const ImVec2& min, const ImVec2& max, const char* text) {
    return LabelOrigin(ImRect(min, max), text);
}

// One shift for a slot whose text changes, or that also holds a caret or icon.
// The sample is fixed for this font size, so typing does not move the line.
inline float SlotShift() {
    struct Cache { const ImFont* font; float size; float shift; };
    static Cache cache{};
    const ImFont* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    if (cache.font == font && cache.size == size) return cache.shift;
    const char probe[] = "\xE6\xA3\x80\xE6\x9F\xA5" "Ag0";
    const Ink ink = Measure(probe, probe + sizeof(probe) - 1);
    const float line = ImGui::GetTextLineHeight();
    cache.font = font;
    cache.size = size;
    cache.shift = ink.visible ? line * 0.5f - (ink.minY + ink.maxY) * 0.5f : 0.0f;
    return cache.shift;
}

inline void Paint(const char* text, ImU32 color, const ImRect& bounds, ImVec2 align, ImVec2 padding) {
    const char* end = text ? ImGui::FindRenderedTextEnd(text) : text;
    if (!text || end <= text) return;
    const ImVec2 origin = LabelOrigin(bounds, text, align, padding);
    const ImVec4 clip(bounds.Min.x, bounds.Min.y, bounds.Max.x, bounds.Max.y);
    ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), origin, color,
                                        text, end, 0.0f, &clip);
}

inline void PaintLastItem(const char* text, ImU32 color) {
    if (!ImGui::IsItemVisible()) return;
    const ImGuiStyle& style = ImGui::GetStyle();
    Paint(text, color, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()),
          style.ButtonTextAlign, style.FramePadding);
}

inline bool SmallButton(const char* label) {
    const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool clicked = ImGui::SmallButton(label);
    ImGui::PopStyleColor();
    PaintLastItem(label, textColor);
    return clicked;
}

// Same input and size as ImGui::Button. The stock label is hidden because it
// centers the em box; the visible strokes are painted on the button centre.
inline bool Button(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f)) {
    const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor();
    PaintLastItem(label, textColor);
    return clicked;
}

}
