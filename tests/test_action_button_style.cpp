#include "AppState.h"
#include "BuiltinThemeScheme.h"
#include "ui/ActionButtonStyle.h"
#include "ui/CloseIconButton.h"
#include "imgui_internal.h"
#include "lucide/IconsLucide.h"
#include <cmath>
#include <cstdio>
#include <filesystem>

using aura::ui::ButtonVariant;
namespace Style = aura::ui::ActionButtonStyle;
static int failures = 0;
static void Check(bool ok, const char* label) {
    if (!ok) { ++failures; std::printf("FAIL %s\n", label); }
}
static bool Same(ImVec4 a, ImVec4 b) {
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

static void CheckCloseGlyphCenter() {
    auto& io = ImGui::GetIO();
    const bool trickle = io.ConfigInputTrickleEventQueue;
    io.ConfigInputTrickleEventQueue = false;
    for (float fontSize : {14.0f, 21.7f, 28.0f}) {
        for (int frame = 0; frame < 5; ++frame) {
            io.AddMousePosEvent(frame < 2 ? -100.f : 77.f, frame < 2 ? -100.f : 80.f);
            io.AddMouseButtonEvent(0, frame == 3);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(20, 20));
            ImGui::SetNextWindowSize(ImVec2(300, 160));
            ImGui::Begin("close glyph geometry", nullptr, ImGuiWindowFlags_NoSavedSettings);
            ImGui::SetCursorScreenPos(ImVec2(60, 70));
            ImGui::PushFont(nullptr, fontSize);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 0));
            aura::ui::CloseIconButton::Draw(ICON_LC_X, ImVec2(34, 20),
                ImVec4(.8f, .8f, .8f, 1), ImVec4(.1f, .1f, .1f, 1));
            if (frame >= 1) {
                unsigned int codepoint = 0;
                ImTextCharFromUtf8(&codepoint, ICON_LC_X, nullptr);
                Check(ImGui::GetFontBaked()->FindGlyphNoFallback((ImWchar)codepoint) != nullptr,
                      "centering test uses the real Lucide X");
                const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
                ImRect ink(vertices[vertices.Size - 4].pos, vertices[vertices.Size - 4].pos);
                for (int i = vertices.Size - 3; i < vertices.Size; ++i) ink.Add(vertices[i].pos);
                const ImRect button(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                const auto* glyph = ImGui::GetFontBaked()->FindGlyph((ImWchar)codepoint);
                auto* texture = io.Fonts->TexData;
                int minX = texture->Width, minY = texture->Height, maxX = -1, maxY = -1;
                const auto& first = vertices[vertices.Size - 4];
                const auto& last = vertices[vertices.Size - 2];
                const float u0 = first.uv.x * texture->Width, v0 = first.uv.y * texture->Height;
                const float u1 = last.uv.x * texture->Width, v1 = last.uv.y * texture->Height;
                for (int y = int(std::ceil(v0)); y < int(v1); ++y) for (int x = int(std::ceil(u0)); x < int(u1); ++x) {
                    const auto* pixel = static_cast<const unsigned char*>(texture->GetPixelsAt(x, y));
                    const int alpha = texture->Format == ImTextureFormat_Alpha8 ? pixel[0] : pixel[3];
                    if (alpha >= 64) { minX = ImMin(minX, x); minY = ImMin(minY, y); maxX = ImMax(maxX, x); maxY = ImMax(maxY, y); }
                }
                const ImVec2 bitmapCenter(ink.Min.x + ((minX + maxX + 1) * .5f - u0) / (u1 - u0) * ink.GetWidth(),
                                          ink.Min.y + ((minY + maxY + 1) * .5f - v0) / (v1 - v0) * ink.GetHeight());
                std::printf("close glyph size=%.1f frame=%d source=%d visible delta=(%.2f,%.2f)\n", fontSize, frame, glyph->SourceIdx, bitmapCenter.x - button.GetCenter().x, bitmapCenter.y - button.GetCenter().y);
                Check(std::fabs(bitmapCenter.x - button.GetCenter().x) <= 1 && std::fabs(bitmapCenter.y - button.GetCenter().y) <= 1, "visible X pixels are centered");
                Check(minX <= maxX && minY <= maxY, "real font texture contains visible close strokes");
            }
            ImGui::PopStyleVar();
            ImGui::PopFont();
            ImGui::End();
            ImGui::Render();
        }
    }
    io.ConfigInputTrickleEventQueue = trickle;
}

static void CheckCloseIconStates() {
    auto& io = ImGui::GetIO();
    const bool trickle = io.ConfigInputTrickleEventQueue;
    io.ConfigInputTrickleEventQueue = false;
    for (int themeId : {0, 1, 2, 3, 10}) {
        const auto theme = MakeBuiltinScheme(static_cast<AppTheme>(themeId));
        const auto surface = TransportContrast::Over(theme.dialogBG, theme.mainWindowBG);
        ImVec4 hover = theme.filterBrowserButtonBG; hover.w *= .5f;
        bool seenNormal = false, seenHover = false, seenActive = false;
        ImU32 normalInk = 0, hoverInk = 0, activeInk = 0;
        for (int frame = 0; frame < 7; ++frame) {
            io.AddMousePosEvent(frame < 2 ? -100.f : 74.f, frame < 2 ? -100.f : 86.f);
            io.AddMouseButtonEvent(0, frame == 3 || frame == 5);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(20, 20));
            ImGui::SetNextWindowSize(ImVec2(300, 160));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, surface);
            ImGui::Begin("close icon", nullptr, ImGuiWindowFlags_NoSavedSettings);
            ImGui::SetCursorScreenPos(ImVec2(60, 70));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme.filterBrowserButtonBG);
            const bool disabled = frame >= 5;
            if (disabled) ImGui::BeginDisabled();
            const int colors = GImGui->ColorStack.Size, vars = GImGui->StyleVarStack.Size;
            const int verticesBefore = ImGui::GetWindowDrawList()->VtxBuffer.Size;
            const bool clicked = aura::ui::CloseIconButton::Draw("X", ImVec2(28, 32),
                theme.sidebarIconInactive, surface);
            const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
            Check(GImGui->ColorStack.Size == colors && GImGui->StyleVarStack.Size == vars, "close icon balances styles");
            Check(ImGui::GetItemRectSize().x == 28 && ImGui::GetItemRectSize().y == 32, "close icon preserves hit area");
            Check(clicked == (frame == 4), "close icon preserves release and disabled behavior");
            if (frame >= 1 && !disabled) {
                Check(ImGui::GetWindowDrawList()->VtxBuffer.Size - verticesBefore == 4,
                      "close button draws only its glyph without a backplate or border");
                const auto ink = ImGui::ColorConvertU32ToFloat4(ImGui::GetWindowDrawList()->VtxBuffer.back().col);
                const auto actual = TransportContrast::Quantize(surface);
                const double contrast = TransportContrast::Ratio(ink, actual);
                std::printf("close theme=%d active=%d hovered=%d contrast=%.4f\n", themeId, active, hovered, contrast);
                Check(contrast >= 3.0, "close icon three-state rendered contrast");
                seenActive |= active; seenHover |= hovered && !active; seenNormal |= !hovered && !active;
                const auto color = ImGui::GetWindowDrawList()->VtxBuffer.back().col;
                if (active) activeInk = color;
                else if (hovered) hoverInk = color;
                else normalInk = color;
            }
            if (disabled) ImGui::EndDisabled();
            ImGui::PopStyleColor(3);
            ImGui::End(); ImGui::PopStyleColor(); ImGui::Render();
        }
        Check(seenNormal && seenHover && seenActive, "close icon samples all three real input states");
        Check(normalInk != hoverInk && hoverInk != activeInk && normalInk != activeInk,
              "close icon state feedback changes the glyph color");
    }
    io.ConfigInputTrickleEventQueue = trickle;
}

static void CheckCloseKeyboardInput() {
    auto& io = ImGui::GetIO();
    int clicks = 0;
    bool sawFocus = false;
    for (int frame = -2; frame < 6; ++frame) {
        io.AddMousePosEvent(-100, -100);
        if (frame == 3) io.AddKeyEvent(ImGuiKey_Space, true);
        if (frame == 4) io.AddKeyEvent(ImGuiKey_Space, false);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20, 20));
        ImGui::SetNextWindowSize(ImVec2(300, 160));
        ImGui::Begin("close keyboard", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::SetCursorScreenPos(ImVec2(60, 70));
        if (frame == 0) ImGui::SetKeyboardFocusHere();
        const int before = ImGui::GetWindowDrawList()->VtxBuffer.Size;
        if (aura::ui::CloseIconButton::Draw(ICON_LC_X, ImVec2(34, 20),
                ImVec4(.65f, .65f, .65f, 1), ImVec4(.1f, .1f, .1f, 1))) ++clicks;
        if (frame >= 1) {
            sawFocus |= ImGui::IsItemFocused() && ImGui::IsItemHovered();
            Check(ImGui::GetWindowDrawList()->VtxBuffer.Size - before == 4,
                  "keyboard focus also draws only the close glyph");
        }
        ImGui::End();
        ImGui::Render();
    }
    Check(sawFocus && clicks == 1, "frameless close preserves keyboard focus and Space activation");
}

static ImRect VisibleQuad(const ImDrawVert& first, const ImDrawVert& opposite, ImTextureData* texture) {
    const float u0 = first.uv.x * texture->Width, v0 = first.uv.y * texture->Height;
    const float u1 = opposite.uv.x * texture->Width, v1 = opposite.uv.y * texture->Height;
    const float uMin = ImMin(u0, u1), uMax = ImMax(u0, u1);
    const float vMin = ImMin(v0, v1), vMax = ImMax(v0, v1);
    int minX = texture->Width, minY = texture->Height, maxX = -1, maxY = -1;
    for (int y = (int)std::ceil(vMin); y < (int)vMax; ++y)
        for (int x = (int)std::ceil(uMin); x < (int)uMax; ++x) {
            if (x < 0 || y < 0 || x >= texture->Width || y >= texture->Height) continue;
            const auto* pixel = static_cast<const unsigned char*>(texture->GetPixelsAt(x, y));
            const int alpha = texture->Format == ImTextureFormat_Alpha8 ? pixel[0] : pixel[3];
            if (alpha >= 64) {
                minX = ImMin(minX, x); minY = ImMin(minY, y);
                maxX = ImMax(maxX, x); maxY = ImMax(maxY, y);
            }
        }
    const float left = ImMin(first.pos.x, opposite.pos.x), right = ImMax(first.pos.x, opposite.pos.x);
    const float top = ImMin(first.pos.y, opposite.pos.y), bottom = ImMax(first.pos.y, opposite.pos.y);
    if (minX > maxX || uMax <= uMin || vMax <= vMin)
        return ImRect(ImVec2(left, top), ImVec2(right, bottom));
    const float scaleX = (right - left) / (uMax - uMin);
    const float scaleY = (bottom - top) / (vMax - vMin);
    return ImRect(ImVec2(left + (minX - uMin) * scaleX, top + (minY - vMin) * scaleY),
                  ImVec2(left + (maxX + 1.0f - uMin) * scaleX, top + (maxY + 1.0f - vMin) * scaleY));
}

static void CheckCenteredLabelInk() {
    auto* texture = ImGui::GetIO().Fonts->TexData;
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    const char* samples[] = {
        "\xE6\xA3\x80\xE6\x9F\xA5\xE6\x9B\xB4\xE6\x96\xB0",
        "Update",
        "\xE6\xA3\x80\xE6\x9F\xA5 Update",
    };
    const char* names[] = {"cjk", "latin", "mixed"};
    bool checkedCjk = false;
    for (int sample = 0; sample < 3; ++sample) {
        for (ImVec2 buttonSize : {ImVec2(160, 36), ImVec2(108, 24)}) {
            ImGui::NewFrame();
            if (!checkedCjk) {
                unsigned int cjk = 0;
                ImTextCharFromUtf8(&cjk, samples[0], nullptr);
                Check(ImGui::GetFontBaked()->FindGlyphNoFallback((ImWchar)cjk) != nullptr,
                      "mixed-script test has a real CJK glyph");
                checkedCjk = true;
            }
            ImGui::SetNextWindowPos(ImVec2(10, 10));
            ImGui::SetNextWindowSize(ImVec2(400, 200));
            ImGui::Begin("##label-ink", nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground |
                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
            ImGui::SetCursorScreenPos(ImVec2(40, 50));
            Style::Draw(samples[sample], buttonSize);
            const ImRect button(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
            ImRect ink;
            bool any = false;
            for (int i = 0; i + 3 < vertices.Size; ) {
                const bool text = !((std::fabs(vertices[i].uv.x - white.x) < 1e-4f &&
                                     std::fabs(vertices[i].uv.y - white.y) < 1e-4f));
                const bool opaque = (vertices[i].col & IM_COL32_A_MASK) != 0;
                if (!text || !opaque) { ++i; continue; }
                const ImRect quad = VisibleQuad(vertices[i], vertices[i + 2], texture);
                if (!any) { ink = quad; any = true; }
                else ink.Add(quad);
                i += 4;
            }
            const ImVec2 delta(ink.GetCenter().x - button.GetCenter().x,
                               ink.GetCenter().y - button.GetCenter().y);
            std::printf("label %s %.0fx%.0f delta=(%.2f,%.2f)\n",
                        names[sample], buttonSize.x, buttonSize.y, delta.x, delta.y);
            Check(any, "button label drew visible glyphs");
            Check(std::fabs(delta.x) <= 1.0f && std::fabs(delta.y) <= 1.0f,
                  "visible label pixels are centered");
            ImGui::End();
            ImGui::Render();
        }
    }
}

int main() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr; io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigNavCursorVisibleAlways = true;
    io.DisplaySize = ImVec2(1600, 1000);
    // Match the actual desktop backend's dynamic glyph rasterization.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const auto sourceHan = std::filesystem::path(__FILE__).parent_path().parent_path() /
        "assets/fonts/SourceHanSansSC-Regular.otf";
#ifdef _WIN32
    if (std::filesystem::exists("C:/Windows/Fonts/segoeui.ttf") && std::filesystem::exists("C:/Windows/Fonts/msyh.ttc")) {
        ImFontConfig config; config.OversampleH = 3; config.OversampleV = 2; config.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", 14, &config);
        config.MergeMode = true;
        io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/msyh.ttc", 14, &config, io.Fonts->GetGlyphRangesChineseFull());
    } else
#endif
    if (std::filesystem::exists(sourceHan)) {
        ImFontConfig config; config.OversampleH = 3; config.OversampleV = 2; config.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF(sourceHan.string().c_str(), 14, &config, io.Fonts->GetGlyphRangesChineseFull());
    } else
        io.Fonts->AddFontDefault();
    ImFontConfig icons;
    icons.MergeMode = true; icons.PixelSnapH = true;
    icons.GlyphMinAdvanceX = 14.0f; icons.OversampleH = icons.OversampleV = 1;
    static const ImWchar iconRange[] = {ICON_MIN_LC, ICON_MAX_LC, 0};
    const auto iconPath = std::filesystem::path(__FILE__).parent_path().parent_path() /
        "thirdparty/lucide/lucide.ttf";
    Check(io.Fonts->AddFontFromFileTTF(iconPath.string().c_str(), 14.0f, &icons, iconRange) != nullptr,
          "load shipped Lucide font");
    CheckCloseGlyphCenter();
    CheckCloseIconStates();
    CheckCloseKeyboardInput();
    const auto theme = MakeBuiltinScheme(static_cast<AppTheme>(3));
    const auto palette = Style::Make(theme, theme.dialogPanelBG, ButtonVariant::Secondary);
    for (int id : {0, 1, 2, 3, 10}) {
        const auto t = MakeBuiltinScheme(static_cast<AppTheme>(id));
        for (auto surface : {t.dialogPanelBG, t.mainWindowBG, t.filterBrowserBG}) {
            const auto normal = Style::Make(t, surface, ButtonVariant::Secondary);
            const auto selected = Style::Make(t, surface, ButtonVariant::Selected);
            Check(!Same(normal.fill, selected.fill) && !Same(normal.hover, selected.hover) &&
                  !Same(normal.active, selected.active), "editing selection remains distinct in every state");
            for (auto role : {ButtonVariant::PrimarySearch, ButtonVariant::PrimaryTransfer,
                              ButtonVariant::DisabledSearch,
                              ButtonVariant::Secondary, ButtonVariant::Quiet, ButtonVariant::Danger,
                              ButtonVariant::Selected}) {
                const auto p = Style::Make(t, surface, role);
                for (auto bg : {p.fill, p.hover, p.active}) {
                    const double ratio = TransportContrast::Ratio(TransportContrast::Quantize(p.text),
                                                                   TransportContrast::Quantize(bg));
                    if (ratio < 4.5) std::printf("theme %d role %d ratio %.3f\n", id, int(role), ratio);
                    Check(ratio >= 4.5, "five-theme text contrast");
                }
            }
        }
    }
    ImGuiID stableId = 0;
    float normalNextY = 0;
    int keyboardClicks = 0;
    // Real ImGui press/release frames, then disabled and loading frames.
    // ImGui needs two layout frames before it accepts input for a new window.
    for (int frame = -2; frame < 11; ++frame) {
        io.AddMousePosEvent(frame < 7 ? 90.0f : -100.0f, frame < 7 ? 90.0f : -100.0f);
        io.AddMouseButtonEvent(0, frame == 1 || frame == 3 || frame == 5);
        if (frame == 8) io.AddKeyEvent(ImGuiKey_Space, true);
        if (frame == 9) io.AddKeyEvent(ImGuiKey_Space, false);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20, 20));
        ImGui::SetNextWindowSize(ImVec2(500, 500));
        ImGui::Begin("buttons", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::SetCursorScreenPos(ImVec2(60, 70));
        ImGui::PushStyleColor(ImGuiCol_BorderShadow, ImVec4(.8f, .2f, .1f, 1));
        const ImGuiStyle before = ImGui::GetStyle();
        const int colorsBefore = GImGui->ColorStack.Size, varsBefore = GImGui->StyleVarStack.Size;
        const bool disabled = frame == 3 || frame == 4;
        const bool loading = frame == 5 || frame == 6;
        if (disabled) ImGui::BeginDisabled();
        bool clicked;
        {
            Style::Scope scope(palette);
            Check(ImGui::GetStyle().Colors[ImGuiCol_BorderShadow].w == 0, "no inset shadow");
            if (frame == 7) ImGui::SetKeyboardFocusHere();
            clicked = Style::Draw("Transfer##stable", ImVec2(180, 32), loading);
            const auto size = ImGui::GetItemRectSize();
            Check(size.x == 180 && size.y == 32, "fixed hit rectangle");
            if (frame == -2) { stableId = ImGui::GetItemID(); normalNextY = ImGui::GetCursorScreenPos().y; }
            Check(stableId == ImGui::GetItemID(), "stable loading ID");
            Check(ImGui::GetCursorScreenPos().y == normalNextY, "loading leaves cursor layout intact");
            if (loading) Check((GImGui->LastItemData.ItemFlags & ImGuiItemFlags_Disabled) != 0, "loading disabled");
        }
        if (disabled) ImGui::EndDisabled();
        if (frame >= 7 && clicked) ++keyboardClicks;
        if (frame < 7 && clicked != (frame == 2))
            std::printf("frame=%d clicked=%d mouse=(%.1f,%.1f) down=%d hovered=%d active=%u stable=%u\n",
                        frame, clicked, io.MousePos.x, io.MousePos.y, io.MouseDown[0],
                        ImGui::IsItemHovered(), GImGui->ActiveId, stableId);
        if (frame < 7) Check(clicked == (frame == 2), "click release and disabled/loading suppression");
        Check(GImGui->ColorStack.Size == colorsBefore && GImGui->StyleVarStack.Size == varsBefore, "balanced styles");
        Check(Same(before.Colors[ImGuiCol_BorderShadow], ImGui::GetStyle().Colors[ImGuiCol_BorderShadow]), "restore parent shadow");
        Check(before.FrameRounding == ImGui::GetStyle().FrameRounding &&
              before.FrameBorderSize == ImGui::GetStyle().FrameBorderSize, "leave input shape unchanged");
        ImGui::PopStyleColor();
        {
            Style::Scope scope(palette);
            const float available = ImGui::GetContentRegionAvail().x;
            Style::Draw("Fill", ImVec2(-1, 0));
            Check(std::fabs(ImGui::GetItemRectSize().x - (available - 1)) < .1f, "preserve fill width");
            Style::Draw("Automatic width", ImVec2(0, 0));
            Check(ImGui::GetItemRectSize().x >= ImGui::CalcTextSize("Automatic width").x, "automatic label width");
        }
        ImGui::End(); ImGui::Render();
    }
    Check(keyboardClicks == 1, "keyboard focus and Space activation");
    {
        ImGui::NewFrame();
        ImGui::PushFont(nullptr, 28.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 8.0f));
        const ImVec2 fitted = Style::EnsureTextCapacity("Apply", ImVec2(24.0f, 12.0f));
        const ImVec2 text = ImGui::CalcTextSize("Apply");
        Check(fitted.x >= text.x + 20.0f - 0.01f && fitted.y >= text.y + 16.0f - 0.01f,
              "fixed height grows to the current font and frame padding");
        const ImVec2 untouched = Style::EnsureTextCapacity("##visibility-switch", ImVec2(42.0f, 24.0f));
        Check(untouched.x == 42.0f && untouched.y == 24.0f, "hidden ids keep their graphic size");
        const ImVec2 fill = Style::EnsureTextCapacity("Fill", ImVec2(-1.0f, 0.0f));
        Check(fill.x == -1.0f && fill.y == 0.0f, "auto and fill sizes stay with ImGui");
        ImGui::PopStyleVar();
        ImGui::PopFont();
        ImGui::EndFrame();
    }
    CheckCenteredLabelInk();
    ImGui::DestroyContext();
    std::printf("action button failures: %d\n", failures);
    return failures ? 1 : 0;
}
