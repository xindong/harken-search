// src/HarkenSearchWidgets.cpp
// Aris UI v1 - widget implementations.
#include "HarkenSearchWidgets.h"
#include "HarkenSearchMetrics.h"
#include "HarkenSearchIcons.h"
#include "../thirdparty/lucide/IconsLucide.h"
#include "Theme.h"
#include "ui/TransportContrast.h"
#include "ui/UiScale.h"
#include "ui/ActionButtonStyle.h"
#include "ui/CloseIconButton.h"
#include "SettingsSearchHighlightSpans.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "TooltipHoverDelay.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

extern bool g_showGuidedTooltips;

namespace aura::ui {

namespace {

static bool g_settingsSearchActive = false;
static std::string g_settingsSearchQuery;
static std::string g_settingsSearchKeywords;
static std::string g_settingsSearchActiveLabel;
static bool g_settingsSearchHitCaptured = false;
static ImGuiID g_settingsSearchLastOverlayId = 0;
static ImVec2 g_settingsSearchHitMin{};
static ImVec2 g_settingsSearchHitMax{};
static std::string g_settingsSearchPulseQuery;
static std::string g_settingsSearchPulseLabel;
static std::string g_settingsSearchPulseKeywords;
static double g_settingsSearchPulseT0 = 0.0;

std::string VisibleSettingsLabel(const char* label) {
    if (!label || !label[0]) return {};
    const char* hash = std::strstr(label, "##");
    if (hash == label) return {};
    if (hash) return std::string(label, static_cast<size_t>(hash - label));
    return label;
}

void CaptureActiveHitRect() {
    if (g_settingsSearchHitCaptured) return;
    if (g_settingsSearchActiveLabel.empty()) return;
    g_settingsSearchHitMin = ImGui::GetItemRectMin();
    g_settingsSearchHitMax = ImGui::GetItemRectMax();
    g_settingsSearchHitCaptured = true;
}

void OverlayLabelHighlight(const std::string& label, SettingsSearchLabelKind kind, const ImVec2* textOrigin) {
    if (!g_settingsSearchActive || g_settingsSearchQuery.empty() || label.empty()) return;
    if (!SettingsLabelIsCurrentHit(label, g_settingsSearchActiveLabel)) return;
    const ImGuiID itemId = ImGui::GetItemID();
    if (itemId != 0 && itemId == g_settingsSearchLastOverlayId) return;
    if (itemId != 0) g_settingsSearchLastOverlayId = itemId;
    std::vector<std::pair<size_t, size_t>> spans =
        BuildSettingsLabelHighlightSpans(label, g_settingsSearchQuery, g_settingsSearchKeywords);
    EnsureActiveSettingsLabelHighlight(spans, label, g_settingsSearchQuery, g_settingsSearchActiveLabel);
    if (spans.empty()) return;

    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    const ImGuiStyle& style = ImGui::GetStyle();
    float textX = itemMin.x;
    float textY = itemMin.y;
    if (textOrigin) {
        textX = textOrigin->x;
        textY = textOrigin->y;
    } else if (kind == SettingsSearchLabelKind::Check) {
        textX += ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
        textY += style.FramePadding.y;
    } else if (kind == SettingsSearchLabelKind::Button) {
        const ImVec2 origin = TextInk::LabelOrigin(ImRect(itemMin, itemMax), label.c_str(),
            style.ButtonTextAlign, style.FramePadding);
        textX = origin.x;
        textY = origin.y;
    } else if (kind == SettingsSearchLabelKind::Separator) {
        textX += style.SeparatorTextPadding.x;
        // Mirror SeparatorTextEx's full horizontal formula (imgui_widgets.cpp label_pos)
        // so the highlight follows SeparatorTextAlign.x if a theme ever sets it non-zero.
        const float availW = ImMax(0.0f, (itemMax.x - itemMin.x) - style.SeparatorTextPadding.x * 2.0f);
        const float titleW = ImGui::CalcTextSize(label.c_str()).x;
        textX += ImMax(0.0f, (availW - titleW) * style.SeparatorTextAlign.x);
        const float bbH = itemMax.y - itemMin.y;
        textY += IM_TRUNC((bbH - fontSize) * style.SeparatorTextAlign.y + 0.99999f);
    } else {
        textY += style.FramePadding.y;
    }

    const ImVec4 selectionColor = ThemeColors::current().resultsSelection;
    const float elapsed = static_cast<float>(ImGui::GetTime() - g_settingsSearchPulseT0);
    const float alpha = SettingsSearchHighlightAlpha(elapsed);
    const ImU32 highlightBgColor =
        ImGui::GetColorU32(ImVec4(selectionColor.x, selectionColor.y, selectionColor.z, alpha));
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const char* textBegin = label.c_str();
    float x = textX;
    size_t cursor = 0;
    const float highlightPadX = 2.0f;
    const float highlightPadY = 1.0f;
    for (const auto& span : spans) {
        if (span.first > cursor) {
            x += ImGui::CalcTextSize(textBegin + cursor, textBegin + span.first).x;
            cursor = span.first;
        }
        const size_t hiEnd = (std::min)(label.size(), span.second);
        if (hiEnd <= cursor) continue;
        const ImVec2 hiSize = ImGui::CalcTextSize(textBegin + cursor, textBegin + hiEnd);
        drawList->AddRectFilled(
            ImVec2(x - highlightPadX, textY - highlightPadY),
            ImVec2(x + hiSize.x + highlightPadX, textY + fontSize + highlightPadY),
            highlightBgColor,
            3.0f);
        x += hiSize.x;
        cursor = hiEnd;
    }
    (void)font;
}

} // namespace

void BeginSettingsSearchHighlight(const char* query, const char* activeLabel, const char* keywords) {
    g_settingsSearchActive = query && query[0];
    g_settingsSearchQuery = g_settingsSearchActive ? query : "";
    g_settingsSearchKeywords = (g_settingsSearchActive && keywords) ? keywords : "";
    g_settingsSearchActiveLabel = activeLabel ? activeLabel : "";
    g_settingsSearchHitCaptured = false;
    g_settingsSearchLastOverlayId = 0;
    g_settingsSearchHitMin = ImVec2();
    g_settingsSearchHitMax = ImVec2();
    if (!g_settingsSearchActive) {
        g_settingsSearchPulseQuery.clear();
        g_settingsSearchPulseLabel.clear();
        g_settingsSearchPulseKeywords.clear();
        g_settingsSearchPulseT0 = 0.0;
        return;
    }
    if (g_settingsSearchQuery != g_settingsSearchPulseQuery ||
        g_settingsSearchActiveLabel != g_settingsSearchPulseLabel ||
        g_settingsSearchKeywords != g_settingsSearchPulseKeywords) {
        g_settingsSearchPulseQuery = g_settingsSearchQuery;
        g_settingsSearchPulseLabel = g_settingsSearchActiveLabel;
        g_settingsSearchPulseKeywords = g_settingsSearchKeywords;
        g_settingsSearchPulseT0 = ImGui::GetTime();
    }
}

void EndSettingsSearchHighlight() {
    g_settingsSearchActive = false;
    g_settingsSearchQuery.clear();
    g_settingsSearchKeywords.clear();
    g_settingsSearchActiveLabel.clear();
    g_settingsSearchPulseQuery.clear();
    g_settingsSearchPulseLabel.clear();
    g_settingsSearchPulseKeywords.clear();
    g_settingsSearchPulseT0 = 0.0;
}

void NotifySettingsSearchLabeledItem(const char* label, SettingsSearchLabelKind kind, const ImVec2* textOrigin) {
    const std::string visible = VisibleSettingsLabel(label);
    if (visible.empty()) return;
    if (!g_settingsSearchQuery.empty() && SettingsLabelIsCurrentHit(visible, g_settingsSearchActiveLabel)) {
        CaptureActiveHitRect();
    }
    OverlayLabelHighlight(visible, kind, textOrigin);
}

void DrawSettingsSearchableLabel(const char* label) {
    ImGui::TextUnformatted(label ? label : "");
    NotifySettingsSearchLabeledItem(label, SettingsSearchLabelKind::Text);
}

bool TakeSettingsSearchHitLayout(ImVec2* outMin, ImVec2* outMax) {
    if (!g_settingsSearchHitCaptured || !outMin || !outMax) return false;
    *outMin = g_settingsSearchHitMin;
    *outMax = g_settingsSearchHitMax;
    return true;
}

// Focus ring (hooked from any widget after its ImGui submit)

void DrawFocusRing() {
    if (!focus::IsKeyboardInputActive()) return;
    if (!ImGui::IsItemFocused())         return;

    ImVec2 pMin = ImGui::GetItemRectMin();
    ImVec2 pMax = ImGui::GetItemRectMax();
    const float gap = aura::ui::metrics::kFocusRingGap;
    pMin.x -= gap; pMin.y -= gap;
    pMax.x += gap; pMax.y += gap;

    const ThemeColorScheme& th = ThemeColors::current();
    ImVec4 c = th.controlAccent;
    c.w *= aura::ui::metrics::kFocusRingAlpha;

    ImGui::GetWindowDrawList()->AddRect(
        pMin, pMax,
        ImGui::ColorConvertFloat4ToU32(c),
        aura::ui::metrics::kRadiusDefault + gap,
        0,
        aura::ui::metrics::kFocusRingWidth);
}

// Shared helpers

namespace {

// Linear interpolate RGBA (t positive = toward b, negative = away) and pack.
ImU32 LerpPack(const ImVec4& a, const ImVec4& b, float t) {
    ImVec4 r{ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
              a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
    return ImGui::ColorConvertFloat4ToU32(r);
}

float ButtonHeight(ButtonSize s) {
    using namespace aura::ui::metrics;
    return s == ButtonSize::Sm ? kHeightSm : s == ButtonSize::Lg ? kHeightLg : kHeightMd;
}
float ButtonPadX(ButtonSize s) {
    using namespace aura::ui::metrics;
    return s == ButtonSize::Sm ? kPadXSm : s == ButtonSize::Lg ? kPadXLg : kPadXMd;
}

struct ButtonPalette { ImU32 bg, bgHover, bgActive, text; };

ButtonPalette ResolveGraphicPalette(ButtonVariant variant) {
    const auto& theme = ThemeColors::current();
    ImVec4 hover = theme.filterBrowserButtonBG;
    hover.w *= variant == ButtonVariant::Icon ? .50f : .40f;
    return {IM_COL32(0, 0, 0, 0), ImGui::ColorConvertFloat4ToU32(hover),
            ImGui::ColorConvertFloat4ToU32(theme.filterBrowserButtonBG),
            ImGui::ColorConvertFloat4ToU32(variant == ButtonVariant::Icon
                ? theme.sidebarIconInactive : theme.interfaceText)};
}

} // anonymous namespace

// Button (Task 7)

namespace {

ImVec2 TextInkCenter(ImFont* font, float size, const char* begin, const char* end,
                     bool visiblePixels = false) {
    ImRect ink(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
    float advance = 0.0f;
    auto* baked = font->GetFontBaked(size);
    const float scale = size / baked->Size;
    for (const char* cursor = begin; cursor < end;) {
        unsigned int codepoint = 0;
        const int length = ImTextCharFromUtf8(&codepoint, cursor, end);
        if (length <= 0) break;
        cursor += length;
        if (const auto* glyph = baked->FindGlyph(static_cast<ImWchar>(codepoint))) {
            if (glyph->Visible) {
                const ImRect bounds = visiblePixels
                    ? CloseIconButton::VisibleGlyphBounds(*glyph, font->OwnerAtlas->TexData)
                    : ImRect(glyph->X0, glyph->Y0, glyph->X1, glyph->Y1);
                ink.Add(ImVec2(advance + bounds.Min.x, bounds.Min.y));
                ink.Add(ImVec2(advance + bounds.Max.x, bounds.Max.y));
            }
            advance += glyph->AdvanceX;
        }
    }
    const ImVec2 center = ink.GetCenter();
    return ink.Min.y < ink.Max.y ? ImVec2(center.x * scale, center.y * scale)
                                : ImVec2(advance * scale * .5f, size * .5f);
}

} // anonymous namespace

float CenteredInkY(ImFont* font, float size, const char* begin, const char* end, float center) {
    return std::round(center - TextInkCenter(font, size, begin, end).y);
}

ImVec2 CenteredInkPosition(ImFont* font, float size, const char* begin, const char* end, ImVec2 center) {
    const ImVec2 inkCenter = TextInkCenter(font, size, begin, end);
    return ImVec2(std::round(center.x - inkCenter.x), std::round(center.y - inkCenter.y));
}

bool Button(const char* label, const ButtonOptions& opts) {
    using namespace aura::ui::metrics;
    const float h = opts.centerInk ? ImMax(ButtonHeight(opts.size), ImGui::GetFontSize() + 2.0f)
                                   : ButtonHeight(opts.size);
    const float vertPad = ImMax(0.0f, (h - ImGui::GetFontSize()) * .5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ButtonPadX(opts.size), vertPad));
    if (opts.disabled) ImGui::BeginDisabled();
    char buf[512];
    if (opts.icon && label) std::snprintf(buf, sizeof(buf), "%s  %s", opts.icon, label);
    else std::snprintf(buf, sizeof(buf), "%s", opts.icon ? opts.icon : label ? label : "");
    const auto drawButton = [&](bool actionStyle) {
        if (!opts.centerInk || opts.loading)
            return actionStyle || opts.loading ? ActionButtonStyle::Draw(buf, ImVec2(0, h), opts.loading)
                                               : ImGui::Button(buf, ImVec2(0, h));
        const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
        const bool clicked = actionStyle ? ActionButtonStyle::Draw(buf, ImVec2(0, h))
                                         : ImGui::Button(buf, ImVec2(0, h));
        ImGui::PopStyleColor();
        if (ImGui::IsItemVisible()) {
            const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            auto* font = ImGui::GetFont();
            auto* draw = ImGui::GetWindowDrawList();
            const float size = ImGui::GetFontSize();
            const float center = (low.y + high.y) * .5f;
            const char* end = ImGui::FindRenderedTextEnd(buf);
            const float left = low.x + ButtonPadX(opts.size);
            const ImVec4 clip(low.x, low.y, high.x, high.y);
            const auto paint = [&](float x, const char* begin, const char* finish) {
                const float y = std::round(center - TextInkCenter(font, size, begin, finish, opts.centerIconPixels).y);
                draw->AddText(font, size, ImVec2(x, y), ink, begin, finish, 0, &clip);
            };
            const std::size_t prefix = opts.icon && label ? std::strlen(opts.icon) : 0;
            if (prefix > 0 && prefix + 2 < static_cast<std::size_t>(end - buf)) {
                const char* text = buf + prefix + 2;
                paint(left, buf, buf + prefix);
                const float advance = font->CalcTextSizeA(size, FLT_MAX, 0, buf, text).x;
                const float labelY = std::round(center - size * .5f);
                draw->AddText(font, size, ImVec2(left + advance, labelY), ink, text, end, 0, &clip);
            } else {
                paint(left, buf, end);
            }
        }
        return clicked;
    };
    bool clicked;
    if (opts.variant == ButtonVariant::Icon || opts.variant == ButtonVariant::Ghost) {
        // Compact glyph tools keep their transparent appearance and old geometry.
        auto palette = ResolveGraphicPalette(opts.variant);
        const bool closeIcon = opts.variant == ButtonVariant::Icon && label &&
            std::strcmp(label, ICON_LC_X) == 0;
        ImGui::PushStyleColor(ImGuiCol_Button, palette.bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.bgHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.bgActive);
        ImGui::PushStyleColor(ImGuiCol_Text, palette.text);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusDefault);
        if (closeIcon && !opts.loading) {
            const auto& theme = ThemeColors::current();
            clicked = CloseIconButton::Draw(buf, ImVec2(0, h), theme.sidebarIconInactive,
                TransportContrast::Over(ActionButtonStyle::CurrentSurface(), theme.mainWindowBG));
        } else {
            if (opts.loading) {
                clicked = ActionButtonStyle::Draw(buf, ImVec2(0, h), true);
            } else {
                const ImU32 labelColor = ImGui::GetColorU32(ImGuiCol_Text);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
                clicked = ImGui::Button(buf, ImVec2(0, h));
                ImGui::PopStyleColor();
                TextInk::PaintLastItem(buf, labelColor);
            }
        }
        if (!closeIcon) DrawFocusRing();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
    } else {
        const ActionButtonStyle::Scope style(ActionButtonStyle::Make(
            ThemeColors::current(), ActionButtonStyle::CurrentSurface(), opts.variant));
        clicked = drawButton(true);
        DrawFocusRing();
    }
    if (opts.disabled) ImGui::EndDisabled();
    ImGui::PopStyleVar();
    if (opts.tooltip && ImGui::IsItemHovered()) HarkenSearch::SetTooltipUngated("%s", opts.tooltip);
    return clicked && !opts.disabled && !opts.loading;
}

bool ActionButton(const char* label, const ImVec2& size, ButtonVariant variant) {
    const ActionButtonStyle::Scope style(ActionButtonStyle::Make(
        ThemeColors::current(), ActionButtonStyle::CurrentSurface(), variant));
    const bool clicked = ActionButtonStyle::Draw(label, size);
    DrawFocusRing();
    return clicked;
}

bool IconButton(const char* icon, const char* tooltip, ButtonSize size) {
    ButtonOptions o;
    o.variant = ButtonVariant::Icon;
    o.size    = size;
    o.tooltip = tooltip;
    // Pass icon as label (anonymous-id trick: ImGui::Button uses the full
    // string as its ID; Lucide glyphs are unique enough here in practice).
    return Button(icon, o);
}

bool SmallActionButton(const char* label, ButtonVariant variant) {
    const ActionButtonStyle::Scope style(ActionButtonStyle::Make(
        ThemeColors::current(), ActionButtonStyle::CurrentSurface(), variant));
    const bool clicked = TextInk::SmallButton(label);
    ActionButtonStyle::Record(label);
    DrawFocusRing();
    return clicked;
}

// TextInput / NumberInput (Task 8)

namespace {
void DrawInputLabel(const char* label, const ThemeColorScheme& th) {
    if (!label || label[0] == '\0' || label[0] == '#') return;
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText));
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, aura::ui::metrics::kGap4));
}

int ResizeLongInput(ImGuiInputTextCallbackData* data) {
    auto* buffer = static_cast<std::vector<char>*>(data->UserData);
    if (data->EventFlag != ImGuiInputTextFlags_CallbackResize || !buffer) return 0;
    buffer->resize((std::max)(static_cast<size_t>(data->BufSize),
                              static_cast<size_t>(data->BufTextLen) + 1));
    data->Buf = buffer->data();
    return 0;
}
} // anon

bool TextInput(const char* label, std::string* value,
               const TextInputOptions& opts, bool* trailingClicked) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();

    DrawInputLabel(label, th);

    const ImVec4 whiteV{1,1,1,1};
    const ImGuiStyle& imguiStyle = ImGui::GetStyle();
    const ImVec4 frameBg = opts.inheritContextColors
        ? imguiStyle.Colors[ImGuiCol_FrameBg]
        : (opts.readonly ? th.popupBG : th.frameBgBase);
    const ImVec4 frameBgHovered = opts.inheritContextColors
        ? imguiStyle.Colors[ImGuiCol_FrameBgHovered]
        : ImGui::ColorConvertU32ToFloat4(LerpPack(th.frameBgBase, whiteV, 0.04f));
    const ImVec4 frameBgActive = opts.inheritContextColors
        ? imguiStyle.Colors[ImGuiCol_FrameBgActive]
        : th.frameBgBase;
    const ImVec4 border = opts.errorText
        ? th.volumeClipColor
        : (opts.inheritContextColors ? imguiStyle.Colors[ImGuiCol_Border] : th.chromeBorder);
    const ImVec4 text = opts.inheritContextColors
        ? imguiStyle.Colors[ImGuiCol_Text]
        : th.interfaceText;
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(frameBg));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
        ImGui::ColorConvertFloat4ToU32(frameBgHovered));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
        ImGui::ColorConvertFloat4ToU32(frameBgActive));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(border));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(text));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(kPadXMd, kPadYMd));

    if (opts.disabled) ImGui::BeginDisabled();

    const bool hasTrailing = opts.trailingIcon != nullptr;
    const float leadingW   = opts.leadingIcon
        ? (ImGui::CalcTextSize(opts.leadingIcon).x + kGap4) : 0.0f;
    const float trailingW  = hasTrailing ? (kIconMd + kPadXMd * 2 + kGap8) : 0.0f;
    const float avail      = opts.width > 0.0f ? opts.width
                                                : ImGui::GetContentRegionAvail().x;
    const float inputW     = avail - trailingW - leadingW;

    ImGui::PushID(label ? label : "##txt");
    ImGui::BeginGroup();

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    if (opts.leadingIcon)
        ImGui::SetCursorScreenPos(ImVec2(origin.x + leadingW, origin.y));

    ImGuiInputTextFlags flags = 0;
    if (opts.readonly)                                    flags |= ImGuiInputTextFlags_ReadOnly;
    if (opts.variant == TextInputVariant::Password)       flags |= ImGuiInputTextFlags_Password;
    if (opts.variant == TextInputVariant::Number)         flags |= ImGuiInputTextFlags_CharsDecimal;
    flags |= opts.inputFlags;

    // Keep ordinary inputs on the stack, but pass long values to ImGui in full.
    // Extra space lets a user edit a selected long metadata name as well.
    char inlineBuffer[1024];
    std::vector<char> longBuffer;
    char* buf = inlineBuffer;
    size_t capacity = sizeof(inlineBuffer);
    // Undo can restore a long value after this active input shrinks below 1024.
    if (value->size() >= capacity || ImGui::GetActiveID() == ImGui::GetID("##in")) {
        longBuffer.resize(value->size() + sizeof(inlineBuffer));
        buf = longBuffer.data();
        capacity = longBuffer.size();
        flags |= ImGuiInputTextFlags_CallbackResize;
    }
    const size_t nCopy = std::min(value->size(), capacity - 1);
    if (nCopy > 0) std::memcpy(buf, value->data(), nCopy);
    buf[nCopy] = '\0';

    ImGui::SetNextItemWidth(inputW > 0 ? inputW : 80.0f);
    bool changed = false;
    if (opts.variant == TextInputVariant::Multiline) {
        const ImVec2 size(inputW > 0 ? inputW : 200.0f,
                          kHeightMd * (float)(opts.multilineRows > 0 ? opts.multilineRows : 3));
        changed = ImGui::InputTextMultiline("##in", buf, capacity, size, flags,
            longBuffer.empty() ? nullptr : ResizeLongInput,
            longBuffer.empty() ? nullptr : &longBuffer);
    } else {
        changed = ImGui::InputTextWithHint("##in",
            opts.placeholder ? opts.placeholder : "",
            buf, capacity, flags,
            longBuffer.empty() ? nullptr : ResizeLongInput,
            longBuffer.empty() ? nullptr : &longBuffer);
    }
    if (opts.leadingIcon && ImGui::IsItemVisible()) {
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const ImVec2 center(std::floor((origin.x + low.x - kGap4) * .5f), (low.y + high.y) * .5f);
        auto* font = ImGui::GetFont();
        const float size = ImGui::GetFontSize();
        const char* end = opts.leadingIcon + std::strlen(opts.leadingIcon);
        ImGui::GetWindowDrawList()->AddText(font, size,
            CenteredInkPosition(font, size, opts.leadingIcon, end, center),
            ImGui::GetColorU32(ImGuiCol_Text), opts.leadingIcon, end);
    }
    DrawFocusRing();

    // EnterReturnsTrue changes the return contract, not the edited buffer.
    *value = longBuffer.empty() ? buf : longBuffer.data();
    if (opts.maxLength > 0 && (int)value->size() > opts.maxLength) {
        value->resize((size_t)opts.maxLength);
    }

    if (hasTrailing) {
        ImGui::SameLine(0, kGap8);
        if (IconButton(opts.trailingIcon, opts.trailingTooltip, ButtonSize::Md)) {
            if (trailingClicked) *trailingClicked = true;
        }
    }
    ImGui::EndGroup();
    ImGui::PopID();

    if (opts.disabled) ImGui::EndDisabled();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);

    if (opts.errorText) {
        ImGui::PushStyleColor(ImGuiCol_Text,
            ImGui::ColorConvertFloat4ToU32(th.volumeClipColor));
        ImGui::TextUnformatted(opts.errorText);
        ImGui::PopStyleColor();
    }
    return changed;
}

// Checkbox / Radio / Toggle (Task 9)

bool Checkbox(const char* label, bool* value, bool disabled) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    const ImVec4 whiteV{1,1,1,1};
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
        LerpPack(th.frameBgBase, whiteV, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
        ImGui::ColorConvertFloat4ToU32(th.controlAccent));
    ImGui::PushStyleColor(ImGuiCol_CheckMark,
        ImGui::ColorConvertFloat4ToU32(th.controlAccent));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(th.chromeBorder));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusTight);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);

    if (disabled) ImGui::BeginDisabled();
    const bool changed = ImGui::Checkbox(label ? label : "##cb", value);
    DrawFocusRing();
    NotifySettingsSearchLabeledItem(label, SettingsSearchLabelKind::Check);
    if (disabled) ImGui::EndDisabled();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(6);
    return changed;
}

bool Radio(const char* label, int* currentValue, int thisValue, bool disabled) {
    const ThemeColorScheme& th = ThemeColors::current();
    const ImVec4 callerText = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, callerText);
    ImGui::PushStyleColor(ImGuiCol_CheckMark,
        ImGui::ColorConvertFloat4ToU32(th.controlAccent));
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));

    if (disabled) ImGui::BeginDisabled();
    const bool changed = ImGui::RadioButton(label ? label : "##rb",
                                            currentValue, thisValue);
    DrawFocusRing();
    NotifySettingsSearchLabeledItem(label, SettingsSearchLabelKind::Check);
    if (disabled) ImGui::EndDisabled();

    ImGui::PopStyleColor(3);
    return changed;
}

bool Toggle(const char* label, bool* value, bool disabled) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    const float trackW = 36.0f, trackH = 18.0f;

    ImGui::PushID(label ? label : "##tg");
    const ImVec2 p = ImGui::GetCursorScreenPos();

    if (disabled) ImGui::BeginDisabled();
    ImGui::InvisibleButton("##track", ImVec2(trackW, trackH));
    const bool clicked = ImGui::IsItemClicked();
    if (clicked && !disabled) *value = !*value;

    const ImU32 trackCol = *value
        ? ImGui::ColorConvertFloat4ToU32(th.controlAccent)
        : ImGui::ColorConvertFloat4ToU32(th.frameBgBase);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + trackW, p.y + trackH),
                      trackCol, trackH * 0.5f);

    const float thumbR  = trackH * 0.40f;
    const float thumbCx = *value ? (p.x + trackW - trackH * 0.5f)
                                 : (p.x + trackH * 0.5f);
    dl->AddCircleFilled(ImVec2(thumbCx, p.y + trackH * 0.5f),
        thumbR,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText), 20);

    DrawFocusRing();

    if (label && label[0] && label[0] != '#') {
        ImGui::SameLine(0, kGap8);
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text,
            ImGui::ColorConvertFloat4ToU32(th.interfaceText));
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
    }
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
    return clicked;
}

bool NumberInput(const char* label, float* value, float min, float max,
                 float step, const char* format, const TextInputOptions& opts) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();

    DrawInputLabel(label, th);

    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(th.chromeBorder));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(kPadXMd, kPadYMd));

    if (opts.disabled) ImGui::BeginDisabled();
    ImGui::PushID(label ? label : "##num");
    const bool changed = ImGui::DragFloat("##v", value, step, min, max, format);
    DrawFocusRing();
    ImGui::PopID();
    if (opts.disabled) ImGui::EndDisabled();

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
    return changed;
}

// Slider (Task 10)

bool SliderFloat(const char* label, float* value, float min, float max,
                 const char* format, bool showValueInline) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive,
        ImGui::ColorConvertFloat4ToU32(th.menuText));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusDefault);
    const bool changed = ImGui::SliderFloat(label ? label : "##sf",
        value, min, max, showValueInline ? format : "");
    DrawFocusRing();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    return changed;
}

bool SliderRange(const char* label, float* minVal, float* maxVal,
                 float min, float max, const char* format) {
    const ThemeColorScheme& th = ThemeColors::current();
    if (label && label[0] && label[0] != '#') {
        DrawInputLabel(label, th);
    }
    ImGui::PushID(label ? label : "##sr");
    // Ensure minVal <= maxVal invariant by clamping slider ranges.
    const bool c1 = SliderFloat("min", minVal, min, *maxVal, format, true);
    const bool c2 = SliderFloat("max", maxVal, *minVal, max, format, true);
    ImGui::PopID();
    return c1 || c2;
}

// Combo / ComboMulti (Task 11)

// Opt-in companion to ordinary action buttons. Keep native combo navigation and
// selection; only its surface, spacing and arrow presentation are different.
static bool FlatCombo(const char* label, int* currentIndex,
                      const char* const items[], int itemCount) {
    using namespace aura::ui::metrics;
    const auto& theme = ThemeColors::current();
    const auto palette = ActionButtonStyle::Make(
        theme, ActionButtonStyle::CurrentSurface(), ButtonVariant::Secondary);
    const ActionButtonStyle::Scope scope(palette);
    const float padY = ImMax(0.0f, (kHeightMd - ImGui::GetFontSize()) * .5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(kPadXMd, padY));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, ActionButtonStyle::ScaledRounding());
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kGap8, kGap8));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, palette.fill);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, palette.hover);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, palette.active);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, palette.fill);
    ImGui::PushStyleColor(ImGuiCol_Header, palette.active);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, palette.hover);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, palette.active);

    const char* preview = (*currentIndex >= 0 && *currentIndex < itemCount)
        ? items[*currentIndex] : "";
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + ImGui::CalcItemWidth(), min.y + ImGui::GetFrameHeight());
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    const bool open = ImGui::BeginCombo(label ? label : "##combo", "", ImGuiComboFlags_NoArrowButton);
    // Draw inside the native item's rectangle. Reserving the arrow width also
    // keeps long translated labels from colliding with the chevron.
    draw->PushClipRect(min, max, true);
    const ImVec2 textMin(min.x + kPadXMd, min.y);
    const ImVec2 textMax(max.x - kHeightMd, max.y);
    if (preview && preview[0]) {
        const ImVec4 clip(textMin.x, textMin.y, textMax.x, textMax.y);
        const ImVec2 origin = TextInk::LabelOrigin(ImRect(textMin, textMax), preview, ImVec2(0.0f, 0.5f));
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), origin, ink, preview, nullptr, 0.0f, &clip);
    }
    const ImVec2 center(max.x - kHeightMd * .5f, (min.y + max.y) * .5f);
    const ImVec2 chevron[] = {ImVec2(center.x - 4, center.y - 2),
                             ImVec2(center.x, center.y + 2), ImVec2(center.x + 4, center.y - 2)};
    draw->AddPolyline(chevron, 3, ink, 0, 1.5f);
    draw->PopClipRect();
    bool changed = false;
    if (open) {
        for (int i = 0; i < itemCount; ++i) {
            ImGui::PushID(i);
            const bool selected = i == *currentIndex;
            if (ImGui::Selectable(items[i], selected)) {
                *currentIndex = i;
                changed = true;
            }
            ImGui::PushStyleColor(ImGuiCol_Button, selected ? palette.active : palette.fill);
            ActionButtonStyle::Record(items[i]);
            ImGui::PopStyleColor();
            if (selected) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    DrawFocusRing();
    // The existing diagnostic audit now covers the matching combo surface too.
    ActionButtonStyle::Record(preview);
    ImGui::PopStyleColor(7);
    ImGui::PopStyleVar(3);
    return changed;
}

bool Combo(const char* label, int* currentIndex,
           const char* const items[], int itemCount, ComboVariant variant) {
    if (variant == ComboVariant::Flat) return FlatCombo(label, currentIndex, items, itemCount);
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    const ImVec4 whiteV{1,1,1,1};
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
        LerpPack(th.frameBgBase, whiteV, 0.04f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(th.chromeBorder));
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupComboBG(th)));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupShadow(th)));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.menuText));
    ImGui::PushStyleColor(ImGuiCol_Header,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionBG(th)));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionHoveredBG(th)));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionActiveBG(th)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(kPadXMd, kPadYMd));

    const char* preview = (*currentIndex >= 0 && *currentIndex < itemCount)
        ? items[*currentIndex] : "";
    bool changed = false;
    if (ImGui::BeginCombo(label ? label : "##combo", preview)) {
        for (int i = 0; i < itemCount; ++i) {
            ImGui::PushID(i);
            const bool selected = (i == *currentIndex);
            if (ImGui::Selectable(items[i], selected)) {
                *currentIndex = i;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    DrawFocusRing();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(10);
    return changed;
}

bool ComboMulti(const char* label, std::vector<bool>* selections,
                const char* const items[], int itemCount) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    if ((int)selections->size() < itemCount) selections->resize((size_t)itemCount, false);

    char preview[64];
    int n = 0;
    for (int i = 0; i < itemCount; ++i) if ((*selections)[i]) ++n;
    if (n == 0)                 std::snprintf(preview, sizeof(preview), "(none)");
    else if (n == itemCount)    std::snprintf(preview, sizeof(preview), "All (%d)", n);
    else                        std::snprintf(preview, sizeof(preview), "%d selected", n);

    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(th.chromeBorder));
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupComboBG(th)));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupShadow(th)));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.menuText));
    ImGui::PushStyleColor(ImGuiCol_Header,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionBG(th)));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionHoveredBG(th)));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionActiveBG(th)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(kPadXMd, kPadYMd));

    bool changed = false;
    if (ImGui::BeginCombo(label ? label : "##multi", preview)) {
        for (int i = 0; i < itemCount; ++i) {
            ImGui::PushID(i);
            bool b = (*selections)[i];
            if (ImGui::Checkbox(items[i], &b)) {
                (*selections)[i] = b;
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    DrawFocusRing();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(8);
    return changed;
}

// Tooltip / Popup (Task 12)

void Tooltip(const char* text) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupTooltipBG(th)));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupBorder(th)));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupShadow(th)));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.menuText));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    HarkenSearch::SetTooltipUngated("%s", text);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
}

namespace {
bool HoveredForHelp() {
    return ::g_showGuidedTooltips && ImGui::IsItemHovered();
}

void ShowSettingsRowTooltip(const SettingsRowOptions& opts) {
    if (HoveredForHelp() && opts.tooltip && opts.tooltip[0]) {
        Tooltip(opts.tooltip);
    }
}

std::string FormatSettingsValue(const char* valueFormat, int value) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), valueFormat && valueFormat[0] ? valueFormat : "%d", value);
    return buf;
}

std::string FormatSettingsValue(const char* valueFormat, float value) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), valueFormat && valueFormat[0] ? valueFormat : "%.1f", value);
    return buf;
}

void DrawSettingsRowLabel(const char* label, bool* enabled, bool* changed) {
    if (enabled) {
        *changed = Checkbox(label, enabled, false) || *changed;
        ImGui::SameLine();
        return;
    }
    if (label && label[0] && label[0] != '#') {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        NotifySettingsSearchLabeledItem(label, SettingsSearchLabelKind::Text);
        ImGui::SameLine();
    }
}

template <typename T, typename SliderFn, typename ParseFn>
bool DrawSettingsSliderRow(const char* label, bool* enabled, T* value,
                           T min, T max, const char* valueFormat,
                           const SettingsRowOptions& opts,
                           SliderFn slider, ParseFn parse, const char* seedFmt) {
    if (!value) return false;
    if (min > max) std::swap(min, max);
    *value = std::clamp(*value, min, max);
    bool changed = false;
    ImGui::PushID(label ? label : "##settingsSlider");
    ImGui::BeginGroup();
    if (opts.disabled) ImGui::BeginDisabled();
    DrawSettingsRowLabel(label, enabled, &changed);
    const bool sliderDisabled = enabled && !*enabled;
    if (sliderDisabled) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ImMax(120.0f, ImGui::GetContentRegionAvail().x * 0.45f));
    T sliderValue = *value;
    if (slider("##slider", &sliderValue, min, max)) {
        *value = std::clamp(sliderValue, min, max);
        changed = true;
    }
    ImGui::SameLine();
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID editingId = ImGui::GetID("##editing");
    const bool editing = storage->GetBool(editingId, false);
    char editBuf[32];
    std::snprintf(editBuf, sizeof(editBuf), seedFmt, *value);
    if (editing) {
        ImGui::SetNextItemWidth(72.0f);
        const bool enter = ImGui::InputText(
            "##value", editBuf, sizeof(editBuf),
            ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue);
        if (enter || ImGui::IsItemDeactivatedAfterEdit()) {
            T next = *value;
            if (parse(editBuf, &next)) {
                next = std::clamp(next, min, max);
                if (next != *value) {
                    *value = next;
                    changed = true;
                }
            }
            storage->SetBool(editingId, false);
        }
    } else {
        const std::string caption = FormatSettingsValue(valueFormat, *value);
        if (ImGui::Selectable(caption.c_str(), false, 0, ImVec2(72.0f, 0.0f))) {
            storage->SetBool(editingId, true);
            ImGui::SetKeyboardFocusHere();
        }
    }
    if (sliderDisabled) ImGui::EndDisabled();
    if (opts.disabled) ImGui::EndDisabled();
    ShowSettingsRowTooltip(opts);
    ImGui::EndGroup();
    ShowSettingsRowTooltip(opts);
    ImGui::PopID();
    return changed;
}
} // anonymous namespace

bool BeginSettingsGroup(const char* id) {
    using namespace aura::ui::metrics;
    (void)id;
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kGap12, style.WindowPadding.y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kGap12, style.ItemSpacing.y));
    ImGui::Dummy(ImVec2(kGap12, 0.0f));
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::BeginGroup();
    ImGui::PushItemWidth(ImMax(80.0f, ImGui::GetContentRegionAvail().x - kGap12));
    return true;
}

void EndSettingsGroup() {
    ImGui::PopItemWidth();
    ImGui::EndGroup();
    ImGui::PopStyleVar(2);
}

bool SettingsToggleRow(const char* label, bool* value, const SettingsRowOptions& opts) {
    if (!value) return false;
    ImGui::BeginGroup();
    if (opts.disabled) ImGui::BeginDisabled();
    const bool changed = Checkbox(label, value, false);
    NotifySettingsSearchLabeledItem(label, SettingsSearchLabelKind::Check);
    if (opts.disabled) ImGui::EndDisabled();
    ShowSettingsRowTooltip(opts);
    ImGui::EndGroup();
    ShowSettingsRowTooltip(opts);
    return changed;
}

bool SettingsSliderRow(const char* label, bool* enabled, int* value,
                       int min, int max, const char* valueFormat,
                       const SettingsRowOptions& opts) {
    return DrawSettingsSliderRow(
        label, enabled, value, min, max, valueFormat, opts,
        [](const char* id, int* current, int lo, int hi) {
            return ImGui::SliderInt(id, current, lo, hi, "");
        },
        [](const char* text, int* out) {
            char* end = nullptr;
            const long parsed = std::strtol(text, &end, 10);
            if (end == text) return false;
            *out = parsed > INT_MAX ? INT_MAX : parsed < INT_MIN ? INT_MIN : static_cast<int>(parsed);
            return true;
        },
        "%d");
}

bool SettingsSliderRow(const char* label, bool* enabled, float* value,
                       float min, float max, const char* valueFormat,
                       const SettingsRowOptions& opts) {
    return DrawSettingsSliderRow(
        label, enabled, value, min, max, valueFormat, opts,
        [](const char* id, float* current, float lo, float hi) {
            return ImGui::SliderFloat(id, current, lo, hi, "");
        },
        [](const char* text, float* out) {
            char* end = nullptr;
            const float parsed = std::strtof(text, &end);
            if (end == text) return false;
            *out = parsed;
            return true;
        },
        "%g");
}

bool SettingsButtonRow(const char* label, const ImVec2& size, const SettingsRowOptions& opts) {
    ImGui::BeginGroup();
    if (opts.disabled) ImGui::BeginDisabled();
    const bool clicked = ActionButton(label ? label : "##settingsButton", size);
    NotifySettingsSearchLabeledItem(label, SettingsSearchLabelKind::Button);
    if (opts.disabled) ImGui::EndDisabled();
    ShowSettingsRowTooltip(opts);
    ImGui::EndGroup();
    ShowSettingsRowTooltip(opts);
    return clicked && !opts.disabled;
}

void TooltipRich(const std::function<void()>& body) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupTooltipBG(th)));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupBorder(th)));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupShadow(th)));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.menuText));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, kRadiusDefault);
    if (HarkenSearch::BeginTooltip()) {
        body();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
}

bool BeginPopup(const char* id) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupMenuBG(th)));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupBorder(th)));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupShadow(th)));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.menuText));
    ImGui::PushStyleColor(ImGuiCol_Header,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionBG(th)));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionHoveredBG(th)));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,
        ImGui::ColorConvertFloat4ToU32(ThemeColors::popupSelectionActiveBG(th)));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    const bool open = ImGui::BeginPopup(id);
    if (!open) {
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(7);
    }
    return open;
}

void EndPopup() {
    ImGui::EndPopup();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(7);
}

// Standalone window helpers.

namespace {

bool DrawStandaloneCaptionButton(const char* id,
                                 StandaloneWindowAction action,
                                 const ImVec2& position,
                                 float extent,
                                 const ThemeColorScheme& th,
                                 bool maximized) {
    using namespace aura::ui::metrics;

    ImGui::SetCursorScreenPos(position);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(extent, extent));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    const ImVec2 center((itemMin.x + itemMax.x) * 0.5f,
                        (itemMin.y + itemMax.y) * 0.5f);

    // All three caption buttons share one hit cell, one hover backplate and
    // one ink rule. The backplate is inset so the group reads as three evenly
    // spaced controls instead of one solid strip.
    const float hoverExtent = ImMax(kHeightSm, extent - kGap8);
    if (hovered || active) {
        ImVec4 background = th.filterBrowserButtonBG;
        if (!active) background.w *= 0.50f;
        drawList->AddRectFilled(
            ImVec2(center.x - hoverExtent * 0.5f, center.y - hoverExtent * 0.5f),
            ImVec2(center.x + hoverExtent * 0.5f, center.y + hoverExtent * 0.5f),
            ImGui::ColorConvertFloat4ToU32(background), kRadiusDefault);
    }

    const char* icon = nullptr;
    switch (action) {
        case StandaloneWindowAction::Minimize:        icon = ICON_LC_MINUS; break;
        case StandaloneWindowAction::ToggleMaximize: icon = maximized ? ICON_LC_COPY : ICON_LC_STOP; break;
        case StandaloneWindowAction::Close:          icon = ICON_LC_X; break;
        case StandaloneWindowAction::None:           break;
    }
    if (!icon) {
        DrawFocusRing();
        return pressed;
    }

    const ImVec4 baseIcon = TransportContrast::ForSurface(
        th.sidebarIconInactive, th.menuBarBG, 3.0);
    const ImVec4& iconColor = (hovered || active) ? th.interfaceText : baseIcon;
    const ImU32 packedIcon = ImGui::ColorConvertFloat4ToU32(iconColor);

    unsigned int codepoint = 0;
    const int iconLength = ImTextCharFromUtf8(&codepoint, icon, nullptr);
    ImFontBaked* baked = ImGui::GetFontBaked();
    const ImFontGlyph* glyph = baked ? baked->FindGlyph((ImWchar)codepoint) : nullptr;
    if (glyph) {
        // Lucide's rasterized quad has unequal transparent margins. Center the
        // visible ink box, not the advance or the padded quad, so minus,
        // square and x share one optical center line.
        const ImRect ink = CloseIconButton::VisibleGlyphBounds(
            *glyph, ImGui::GetFont()->OwnerAtlas->TexData);
        const ImVec2 inkCenter = ink.GetCenter();
        // Minus, square and x have different ink extents at one em size. Give
        // their largest ink dimension the same target so the three read as one
        // set instead of a 10 px line, a 12 px square and an 8 px x.
        const float inkExtent = ImMax(ink.GetWidth(), ink.GetHeight());
        const float iconScale = inkExtent > 0.0f ? kIconXs / inkExtent : 1.0f;
        const float iconFontSize = ImGui::GetFontSize() * iconScale;
        const ImVec2 origin(ImFloor(center.x - inkCenter.x * iconScale + 0.5f),
                            ImFloor(center.y - inkCenter.y * iconScale + 0.5f));
        drawList->AddText(ImGui::GetFont(), iconFontSize, origin,
                          packedIcon, icon, icon + iconLength);
    }

    DrawFocusRing();
    return pressed;
}

} // anonymous namespace

void OpenStandaloneWindow(StandaloneWindowState* state) {
    if (!state) return;
    state->open = true;
    state->minimized = false;
    state->requestFocus = true;
    state->requestRestoreSize = true;
}

void CloseStandaloneWindow(StandaloneWindowState* state) {
    if (!state) return;
    state->open = false;
    state->minimized = false;
    state->maximized = false;
    state->requestMove = false;
}

float StandaloneCaptionHeight() {
    return aura::ui::metrics::kHeightLg;
}

StandaloneWindowAction DrawStandaloneCaptionStrip(const char* title, bool maximized,
                                                   bool* titleDragging) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    const ImVec2 windowPos = ImGui::GetWindowPos();
    const ImVec2 windowSize = ImGui::GetWindowSize();
    const float titleHeight = kHeightLg;
    const float captionExtent = titleHeight;
    const float actionStripWidth = captionExtent * 3.0f;
    float dragWidth = windowSize.x - actionStripWidth;
    if (dragWidth < kGap24) dragWidth = kGap24;

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(
        windowPos,
        ImVec2(windowPos.x + windowSize.x, windowPos.y + titleHeight),
        ImGui::ColorConvertFloat4ToU32(th.menuBarBG));
    drawList->AddLine(
        ImVec2(windowPos.x, windowPos.y + titleHeight),
        ImVec2(windowPos.x + windowSize.x, windowPos.y + titleHeight),
        ImGui::ColorConvertFloat4ToU32(th.chromeBorder));

    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    ImGui::SetCursorScreenPos(windowPos);
    ImGui::InvisibleButton("##TitleDrag", ImVec2(dragWidth, titleHeight));
    if (titleDragging) {
        *titleDragging = ImGui::IsItemActive() &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    }
    ImGui::PopItemFlag();

    if (title && title[0] != '\0') {
        const ImVec4 clipRect(
            windowPos.x + kGap16,
            windowPos.y,
            windowPos.x + dragWidth - kGap8,
            windowPos.y + titleHeight);
        drawList->AddText(
            ImGui::GetFont(), ImGui::GetFontSize(),
            TextInk::LabelOrigin(
                ImRect(ImVec2(windowPos.x + kGap16, windowPos.y),
                       ImVec2(windowPos.x + dragWidth - kGap8, windowPos.y + titleHeight)),
                title, ImVec2(0.0f, 0.5f)),
            ImGui::ColorConvertFloat4ToU32(th.menuText),
            title, nullptr, 0.0f, &clipRect);
    }

    StandaloneWindowAction action = StandaloneWindowAction::None;
    ImVec2 captionPos(windowPos.x + windowSize.x - actionStripWidth, windowPos.y);
    if (DrawStandaloneCaptionButton("##Minimize", StandaloneWindowAction::Minimize,
                                    captionPos, captionExtent, th, maximized)) {
        action = StandaloneWindowAction::Minimize;
    }
    captionPos.x += captionExtent;
    if (DrawStandaloneCaptionButton("##ToggleMaximize", StandaloneWindowAction::ToggleMaximize,
                                    captionPos, captionExtent, th, maximized)) {
        action = StandaloneWindowAction::ToggleMaximize;
    }
    captionPos.x += captionExtent;
    if (DrawStandaloneCaptionButton("##Close", StandaloneWindowAction::Close,
                                    captionPos, captionExtent, th, maximized)) {
        action = StandaloneWindowAction::Close;
    }
    return action;
}

bool BeginStandaloneWindow(const char* title, const char* stableId,
                           StandaloneWindowState* state,
                           const StandaloneWindowOptions& options) {
    using namespace aura::ui::metrics;
    if (!state || !stableId || stableId[0] == '\0' || !state->open || state->minimized) {
        return false;
    }

    const char* id = stableId;
    while (*id == '#') ++id;
    if (*id == '\0') return false;
    const std::string normalizedId(id);

    const ThemeColorScheme& th = ThemeColors::current();
    ImGui::SetNextWindowSize(options.defaultSize, ImGuiCond_FirstUseEver);
    if (options.rememberSize && state->requestRestoreSize &&
        state->hasRememberedSize && !state->maximized) {
        // Reopen at the size the user left the window with. This is applied
        // once per open, not every frame, so an interactive edge drag is never
        // overwritten by the size recorded on the previous frame.
        ImGui::SetNextWindowSize(state->rememberedSize, ImGuiCond_Always);
    }
    state->requestRestoreSize = false;
    ImGui::SetNextWindowSizeConstraints(options.minimumSize, ImVec2(FLT_MAX, FLT_MAX));
    if (options.centerOnFirstUse) {
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                               ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    }
    if (state->requestFocus) {
        ImGui::SetNextWindowFocus();
    }
    if (state->maximized) {
        state->requestMove = false;
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(viewport->WorkSize, ImGuiCond_Always);
    } else if (state->requestMove) {
        ImGui::SetNextWindowPos(state->restorePos, ImGuiCond_Always);
        state->requestMove = false;
    }

    std::string windowLabel = title ? title : "";
    windowLabel += "###";
    windowLabel += normalizedId;
    if (state->maximized) windowLabel += "__Maximized";

    const ImVec4 windowBackground = options.windowBackground.x >= 0.0f
        ? options.windowBackground : th.mainWindowBG;
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
        ImGui::ColorConvertFloat4ToU32(windowBackground));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(th.chromeBorder));
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.interfaceText));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, kRadiusTight);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kGap16, kGap16));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar |
                             ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoMove;
    if (state->maximized) flags |= ImGuiWindowFlags_NoResize;
    const bool visible = ImGui::Begin(windowLabel.c_str(), &state->open, flags);
    state->requestFocus = false;
    if (!visible || !state->open) {
        if (!state->open) {
            CloseStandaloneWindow(state);
        }
        EndStandaloneWindow();
        return false;
    }

    if (options.closeOnEscape && !ImGui::GetIO().WantTextInput &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        CloseStandaloneWindow(state);
        EndStandaloneWindow();
        return false;
    }

    if (!state->maximized) {
        state->rememberedSize = ImGui::GetWindowSize();
        state->hasRememberedSize = true;
    }

    const ImVec2 windowPos = ImGui::GetWindowPos();
    const ImVec2 windowSize = ImGui::GetWindowSize();
    ImGui::PushID(normalizedId.c_str());
    bool draggingTitle = false;
    StandaloneWindowAction action = DrawStandaloneCaptionStrip(
        title, state->maximized, &draggingTitle);
    ImGui::PopID();

    if (draggingTitle && !state->maximized) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        state->restorePos = ImVec2(windowPos.x + delta.x, windowPos.y + delta.y);
        state->requestMove = true;
    }

    switch (action) {
        case StandaloneWindowAction::Minimize:
            state->minimized = true;
            EndStandaloneWindow();
            return false;
        case StandaloneWindowAction::ToggleMaximize:
            if (state->maximized) {
                state->maximized = false;
            } else {
                state->restorePos = windowPos;
                state->restoreSize = windowSize;
                state->maximized = true;
            }
            state->requestMove = false;
            state->requestFocus = true;
            break;
        case StandaloneWindowAction::Close:
            CloseStandaloneWindow(state);
            EndStandaloneWindow();
            return false;
        case StandaloneWindowAction::None:
            break;
    }

    ImGui::SetCursorScreenPos(
        ImVec2(windowPos.x + kGap16, windowPos.y + kHeightLg + kGap16));
    return true;
}

void EndStandaloneWindow() {
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}

namespace {

struct StandaloneFooterLayout {
    ImGuiWindow* window = nullptr;
    bool active = false;
    float rowY = 0.0f;
    float leftX = 0.0f;
    float rightX = 0.0f;
};

StandaloneFooterLayout g_standaloneFooter;

} // namespace

float StandaloneWindowFooterHeight() {
    return aura::ui::metrics::kHeightLg;
}

float StandaloneWindowBodyHeight() {
    using namespace aura::ui::metrics;
    return (std::max)(0.0f, ImGui::GetContentRegionAvail().y -
        StandaloneWindowFooterHeight() - kGap12);
}

void BeginStandaloneWindowFooter() {
    using namespace aura::ui::metrics;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec2 padding = ImGui::GetStyle().WindowPadding;
    const float innerHeight = StandaloneWindowFooterHeight();

    g_standaloneFooter = StandaloneFooterLayout{};
    g_standaloneFooter.active = true;
    g_standaloneFooter.window = window;
    g_standaloneFooter.rowY = window->Size.y - padding.y - innerHeight;
    g_standaloneFooter.leftX = padding.x;
    g_standaloneFooter.rightX = window->Size.x - padding.x;

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 windowPos = window->Pos;
    const float dividerY = windowPos.y + g_standaloneFooter.rowY - kGap12 * 0.5f;
    drawList->AddLine(
        ImVec2(windowPos.x + padding.x, dividerY),
        ImVec2(windowPos.x + window->Size.x - padding.x, dividerY),
        ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);

    ImGui::SetCursorPosY(g_standaloneFooter.rowY);
}

bool StandaloneWindowFooterButton(const char* label, const ImVec2& size,
                                  ButtonVariant variant,
                                  StandaloneWindowFooterAlign align) {
    using namespace aura::ui::metrics;
    if (!g_standaloneFooter.active ||
        g_standaloneFooter.window != ImGui::GetCurrentWindow()) return false;

    const float height = size.y > 0.0f ? size.y : kHeightLg;
    const float width = size.x > 0.0f ? size.x
        : ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    float x = 0.0f;
    if (align == StandaloneWindowFooterAlign::Right) {
        g_standaloneFooter.rightX -= width;
        x = g_standaloneFooter.rightX;
    } else {
        x = g_standaloneFooter.leftX;
        g_standaloneFooter.leftX += width + kGap12;
    }

    ImGui::SetCursorPos(ImVec2(x, g_standaloneFooter.rowY));
    ImGui::PushID(label);
    const bool clicked = ActionButton(label, ImVec2(width, height), variant);
    ImGui::PopID();
    if (align == StandaloneWindowFooterAlign::Right) {
        g_standaloneFooter.rightX -= kGap12;
    }
    return clicked;
}

void EndStandaloneWindowFooter() {
    g_standaloneFooter = StandaloneFooterLayout{};
}

// Modal dialog helpers.

// The single modal surface used by every dialog in the app: one rounded
// panel with a macOS-style caption bar. The bar carries the left-aligned
// title, an optional close button on the right, and it is the drag zone,
// because ImGui only moves windows by a title bar this surface does not use.
bool BeginAlertDialog(const char* id, const char* title, ImGuiWindowFlags flags,
                      bool showClose, const std::function<void()>* onCaptionClose) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemeColors::popupModalBG(th));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ThemeColors::popupModalBG(th));
    ImGui::PushStyleColor(ImGuiCol_Border, ThemeColors::popupBorder(th));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow, ThemeColors::popupShadow(th));
    ImGui::PushStyleColor(ImGuiCol_Text, th.menuText);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, aura::ui::dpi::Px(kRadiusDialog));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, aura::ui::dpi::Px(kRadiusDialog));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kGap24, kGap16));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kGap12, kGap12));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    const bool visible = ImGui::BeginPopupModal(
        id, nullptr, flags | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
    if (!visible) {
        ImGui::PopStyleVar(5);
        ImGui::PopStyleColor(5);
        return false;
    }

    const ImVec2 windowPos = ImGui::GetWindowPos();
    const ImVec2 windowSize = ImGui::GetWindowSize();
    constexpr float kCaptionBorder = 1.0f;  // keep the panel outline visible
    const float barHeight = kHeightLg;
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    // The caption must read as its own strip in every theme, so the step comes
    // from the panel colour itself instead of one theme's chrome colour.
    const ImVec4 dialogBG = ThemeColors::popupModalBG(th);
    const float dialogLuma = 0.2126f * dialogBG.x + 0.7152f * dialogBG.y + 0.0722f * dialogBG.z;
    const ImVec4 captionStep(1.0f, 1.0f, 1.0f, 1.0f);
    const float captionMix = dialogLuma > 0.5f ? 0.08f : 0.11f;
    const ImVec4 captionBG(
        dialogLuma > 0.5f ? dialogBG.x * (1.0f - captionMix)
                          : dialogBG.x + (captionStep.x - dialogBG.x) * captionMix,
        dialogLuma > 0.5f ? dialogBG.y * (1.0f - captionMix)
                          : dialogBG.y + (captionStep.y - dialogBG.y) * captionMix,
        dialogLuma > 0.5f ? dialogBG.z * (1.0f - captionMix)
                          : dialogBG.z + (captionStep.z - dialogBG.z) * captionMix,
        1.0f);

    // Caption bar sits inside the panel outline and follows the top corners.
    drawList->AddRectFilled(
        ImVec2(windowPos.x + kCaptionBorder, windowPos.y + kCaptionBorder),
        ImVec2(windowPos.x + windowSize.x - kCaptionBorder, windowPos.y + barHeight),
        ImGui::ColorConvertFloat4ToU32(captionBG),
        aura::ui::dpi::Px(kRadiusDialog) - kCaptionBorder, ImDrawFlags_RoundCornersTop);

    ImGui::PushID(title && *title ? title : id);
    // The caption widgets are placed by screen position, so they must not feed
    // the auto-fit content size (that would grow the dialog every frame).
    ImGuiWindow* dialogWindow = ImGui::GetCurrentWindow();
    const ImVec2 captionCursorMax = dialogWindow->DC.CursorMaxPos;
    const float actionStripWidth = showClose ? barHeight : 0.0f;
    float dragWidth = windowSize.x - kCaptionBorder * 2.0f - actionStripWidth;
    if (dragWidth < kGap24) dragWidth = kGap24;

    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    ImGui::SetCursorScreenPos(ImVec2(windowPos.x + kCaptionBorder,
                                     windowPos.y + kCaptionBorder));
    ImGui::InvisibleButton("##DialogCaptionDrag",
                           ImVec2(dragWidth, barHeight - kCaptionBorder));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        ImGui::SetWindowPos(ImVec2(windowPos.x + delta.x, windowPos.y + delta.y));
    }
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    ImGui::PopItemFlag();

    if (title && *title) {
        const char* end = title;
        while (*end && !(end[0] == '#' && end[1] == '#')) ++end;
        if (end != title) {
            const ImVec4 clipRect(
                windowPos.x + kGap16, windowPos.y,
                windowPos.x + kGap16 + dragWidth - kGap16 * 2.0f, windowPos.y + barHeight);
            drawList->AddText(
                ImGui::GetFont(), ImGui::GetFontSize(),
                TextInk::LabelOrigin(
                    ImRect(ImVec2(windowPos.x + kGap16, windowPos.y),
                           ImVec2(windowPos.x + kGap16 + dragWidth - kGap16 * 2.0f, windowPos.y + barHeight)),
                    title, ImVec2(0.0f, 0.5f)),
                ImGui::ColorConvertFloat4ToU32(th.menuText),
                title, end, 0.0f, &clipRect);
        }
    }

    if (showClose) {
        const ImVec2 closePos(windowPos.x + windowSize.x - kCaptionBorder - barHeight,
                              windowPos.y + kCaptionBorder);
        if (DrawStandaloneCaptionButton("##DialogClose", StandaloneWindowAction::Close,
                                        closePos, barHeight - kCaptionBorder, th, false)) {
            if (onCaptionClose && *onCaptionClose) (*onCaptionClose)();
            ImGui::CloseCurrentPopup();
        }
    }
    dialogWindow->DC.CursorMaxPos = captionCursorMax;
    ImGui::PopID();

    ImGui::SetCursorScreenPos(
        ImVec2(windowPos.x + kGap24, windowPos.y + barHeight + kGap12));
    return true;
}

void EndAlertDialog() {
    ImGui::EndPopup();
    ImGui::PopStyleVar(5);
    ImGui::PopStyleColor(5);
}

// Panel / SectionHeader / Divider (Task 14)

bool BeginPanel(const char* id, PanelVariant variant, float width, float height, ImGuiWindowFlags wflags) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();

    ImU32 bg = 0, border = 0;
    switch (variant) {
        case PanelVariant::Peer:
            bg     = ImGui::ColorConvertFloat4ToU32(ThemeColors::peerPanelBG(th));
            border = ImGui::ColorConvertFloat4ToU32(ThemeColors::peerPanelOutline(th));
            break;
        case PanelVariant::Surface:
            bg     = ImGui::ColorConvertFloat4ToU32(th.resultsBG);
            border = ImGui::ColorConvertFloat4ToU32(th.chromeBorder);
            break;
        case PanelVariant::Inset:
            bg     = ImGui::ColorConvertFloat4ToU32(th.dialogPanelBG);
            border = ImGui::ColorConvertFloat4ToU32(th.chromeBorder);
            break;
    }

    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleColor(ImGuiCol_Border,  border);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, kRadiusPanel);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kGap16, kGap16));

    const ImGuiChildFlags cflags = ImGuiChildFlags_Borders;
    const bool visible = ImGui::BeginChild(id, ImVec2(width, height), cflags, wflags);
    if (!visible) {
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    }
    return visible;
}

void EndPanel() {
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

void Divider(DividerVariant v) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    const float alpha = (v == DividerVariant::Strong) ? 0.30f : 0.15f;
    ImVec4 c = th.chromeBorder; c.w *= alpha;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = ImGui::GetContentRegionAvail().x;
    const float  inset = (v == DividerVariant::Inset) ? kGap16 : 0.0f;
    ImGui::GetWindowDrawList()->AddLine(
        ImVec2(p.x + inset, p.y),
        ImVec2(p.x + w - inset, p.y),
        ImGui::ColorConvertFloat4ToU32(c), 1.0f);
    ImGui::Dummy(ImVec2(0, kGap4));
}

bool SectionHeader(const char* title, bool* expanded,
                   const std::function<void()>& trailing) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();
    bool content = true;

    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.menuText));

    if (expanded) {
        // Lucide chevrons not yet merged (Task 4 deferred); use ASCII fallback
        // so Section is usable now. Post-Task-4, swap to ICON_LC_CHEVRON_*.
        const char* arrow = *expanded ? "v " : "> ";
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%s  %s", arrow, title ? title : "");
        const ImVec2 sz(ImGui::CalcTextSize(buf).x + kPadXMd * 2, kHeightMd);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton(buf, sz);
        if (ImGui::IsItemClicked()) *expanded = !*expanded;
        const ImVec2 textPos = TextInk::LabelOrigin(
            ImRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y)), buf, ImVec2(0.0f, 0.5f));
        ImGui::GetWindowDrawList()->AddText(textPos, ImGui::GetColorU32(ImGuiCol_Text), buf);
        const float prefixW = ImGui::CalcTextSize(arrow).x + ImGui::CalcTextSize("  ").x;
        const ImVec2 titleOrigin(textPos.x + prefixW, textPos.y);
        NotifySettingsSearchLabeledItem(title, SettingsSearchLabelKind::Text, &titleOrigin);
        content = *expanded;
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(title ? title : "");
        NotifySettingsSearchLabeledItem(title, SettingsSearchLabelKind::Text);
    }

    if (trailing) {
        ImGui::SameLine();
        const float avail = ImGui::GetContentRegionAvail().x;
        // Rough right-align - exact trailing width varies; caller handles.
        if (avail > 0) ImGui::SameLine(avail);
        trailing();
    }
    ImGui::PopStyleColor();

    Divider(DividerVariant::Subtle);
    return content;
}

ImVec4 LerpColor(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t);
}

// Workflow feedback controls.

void ScanJobCard(const char* id, const ScanJobCardOptions& options) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();

    const char* statusLabel = "Queued";
    ImVec4 statusColor = th.resultsSecondaryText;
    switch (options.status) {
        case ScanJobStatus::Running:
            statusLabel = "Running";
            statusColor = th.controlAccent;
            break;
        case ScanJobStatus::Paused:
            statusLabel = "Paused";
            statusColor = th.meterWarning;
            break;
        case ScanJobStatus::Complete:
            statusLabel = "Complete";
            statusColor = th.volumeColor;
            break;
        case ScanJobStatus::Failed:
            statusLabel = "Failed";
            statusColor = th.volumeClipColor;
            break;
        case ScanJobStatus::Queued:
        default:
            break;
    }

    if (!BeginPanel(id, PanelVariant::Surface, 0.0f, 104.0f)) return;

    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(th.resultsText));
    ImGui::TextUnformatted(options.title ? options.title : "Scan job");
    ImGui::PopStyleColor();

    const float statusWidth = ImGui::CalcTextSize(statusLabel).x;
    ImGui::SameLine(ImGui::GetContentRegionMax().x - statusWidth);
    ImGui::PushStyleColor(ImGuiCol_Text,
        ImGui::ColorConvertFloat4ToU32(statusColor));
    ImGui::TextUnformatted(statusLabel);
    ImGui::PopStyleColor();

    if (options.detail && options.detail[0] != '\0') {
        ImGui::PushStyleColor(ImGuiCol_Text,
            ImGui::ColorConvertFloat4ToU32(th.resultsSecondaryText));
        ImGui::TextUnformatted(options.detail);
        ImGui::PopStyleColor();
    }

    const float progress = std::clamp(options.progress, 0.0f, 1.0f);
    char overlay[96];
    if (options.total > 0) {
        std::snprintf(overlay, sizeof(overlay), "%d / %d", options.current, options.total);
    } else {
        std::snprintf(overlay, sizeof(overlay), "Waiting");
    }
    ImGui::PushStyleColor(ImGuiCol_FrameBg,
        ImGui::ColorConvertFloat4ToU32(th.frameBgBase));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
        ImGui::ColorConvertFloat4ToU32(statusColor));
    ImGui::ProgressBar(progress, ImVec2(-1.0f, kHeightSm), overlay);
    ImGui::PopStyleColor(2);

    if (options.itemsPerSecond > 0.0f) {
        char rate[64];
        std::snprintf(rate, sizeof(rate), "%.1f items/s", options.itemsPerSecond);
        ImGui::PushStyleColor(ImGuiCol_Text,
            ImGui::ColorConvertFloat4ToU32(th.resultsSecondaryText));
        ImGui::TextUnformatted(rate);
        ImGui::PopStyleColor();
    }

    EndPanel();
}

void DrawUnifiedProgressBar(float fraction, const ImVec2& sizeArg,
                            const char* overlayText, bool splitTextContrast) {
    auto mixColor = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    auto withAlpha = [](const ImVec4& c, float alpha) -> ImVec4 {
        return ImVec4(c.x, c.y, c.z, alpha);
    };
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    float barW = sizeArg.x > 0 ? sizeArg.x : ImGui::GetContentRegionAvail().x;
    float barH = sizeArg.y > 0 ? sizeArg.y : 10.0f;
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 size(barW, barH);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& tcs = ThemeColors::current();
    const float rounding = 2.0f;
    ImU32 colTrack = ImGui::GetColorU32(ImGuiCol_FrameBg);
    ImU32 colFill = ImGui::GetColorU32(withAlpha(tcs.controlAccent, 1.0f));
    ImU32 colBorder = ImGui::GetColorU32(ImGuiCol_Border, 0.5f);
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), colTrack, rounding);
    if (fraction > 0.001f) {
        float fillW = size.x * fraction;
        dl->AddRectFilled(pos, ImVec2(pos.x + fillW, pos.y + size.y), colFill, rounding);
    }
    dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), colBorder, rounding);
    if (overlayText && overlayText[0]) {
        ImVec2 textPos = TextInk::LabelOrigin(
            ImRect(pos, ImVec2(pos.x + size.x, pos.y + size.y)), overlayText, ImVec2(0.5f, 0.5f));
        if (splitTextContrast) {
            const float fillEnd = pos.x + size.x * fraction;
            const ImVec4 fillInk = TransportContrast::ForSurface(tcs.interfaceText, tcs.controlAccent, 4.5);
            const ImVec4 trackInk = TransportContrast::ForSurface(tcs.interfaceText, tcs.frameBgBase, 4.5);
            dl->PushClipRect(pos, ImVec2(fillEnd, pos.y + size.y), true);
            dl->AddText(textPos, ImGui::GetColorU32(fillInk), overlayText);
            dl->PopClipRect();
            dl->PushClipRect(ImVec2(fillEnd, pos.y), ImVec2(pos.x + size.x, pos.y + size.y), true);
            dl->AddText(textPos, ImGui::GetColorU32(trackInk), overlayText);
            dl->PopClipRect();
        } else {
            const ImVec4 textCol = fraction >= 0.55f
                ? withAlpha(mixColor(tcs.mainWindowBG, tcs.interfaceText, 0.24f), 1.0f)
                : withAlpha(tcs.interfaceText, 1.0f);
            const ImVec4 shadowCol = fraction >= 0.55f
                ? withAlpha(mixColor(tcs.mainWindowBG, tcs.chromeBorder, 0.56f), 0.26f)
                : withAlpha(mixColor(tcs.mainWindowBG, tcs.chromeBorder, 0.60f), 0.74f);
            dl->AddText(ImVec2(textPos.x + 1, textPos.y + 1), ImGui::GetColorU32(shadowCol), overlayText);
            dl->AddText(textPos, ImGui::GetColorU32(textCol), overlayText);
        }
    }
    ImGui::Dummy(size);
}

void RecoveryBanner(const char* id, const RecoveryBannerOptions& options,
                    const std::function<void()>& actions) {
    using namespace aura::ui::metrics;
    const ThemeColorScheme& th = ThemeColors::current();

    ImVec4 intentColor = th.diagnosticOverlayAccent;
    switch (options.intent) {
        case RecoveryBannerIntent::Warning:
            intentColor = th.meterWarning;
            break;
        case RecoveryBannerIntent::Danger:
            intentColor = th.volumeClipColor;
            break;
        case RecoveryBannerIntent::Info:
        default:
            break;
    }
    const ImVec4 background = LerpColor(th.resultsBG, intentColor, 0.10f);
    const ImVec4 border = LerpColor(th.chromeBorder, intentColor, 0.38f);

    ImGui::PushStyleColor(ImGuiCol_ChildBg,
        ImGui::ColorConvertFloat4ToU32(background));
    ImGui::PushStyleColor(ImGuiCol_Border,
        ImGui::ColorConvertFloat4ToU32(border));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, kRadiusDefault);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kGap12, kGap8));

    const bool visible = ImGui::BeginChild(
        id ? id : "##recoveryBanner",
        ImVec2(0.0f, options.height),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar);
    if (visible) {
        const ImVec2 topLeft = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddRectFilled(
            topLeft,
            ImVec2(topLeft.x + 3.0f, topLeft.y + ImGui::GetWindowHeight()),
            ImGui::ColorConvertFloat4ToU32(intentColor),
            kRadiusDefault,
            ImDrawFlags_RoundCornersLeft);

        const float textWidth = actions
            ? std::max(80.0f, ImGui::GetContentRegionAvail().x - options.actionWidth - kGap16)
            : ImGui::GetContentRegionAvail().x;
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + textWidth);
        ImGui::PushStyleColor(ImGuiCol_Text,
            ImGui::ColorConvertFloat4ToU32(intentColor));
        ImGui::TextUnformatted(options.title ? options.title : "Recovery");
        ImGui::PopStyleColor();
        if (options.message && options.message[0] != '\0') {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImGui::ColorConvertFloat4ToU32(th.resultsText));
            ImGui::TextUnformatted(options.message);
            ImGui::PopStyleColor();
        }
        if (options.loading) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImGui::ColorConvertFloat4ToU32(th.resultsSecondaryText));
            ImGui::TextUnformatted("...");
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();

        if (actions) {
            ImGui::SameLine();
            const float actionX = ImGui::GetWindowContentRegionMax().x - options.actionWidth;
            if (ImGui::GetCursorPosX() < actionX) ImGui::SetCursorPosX(actionX);
            actions();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

}
