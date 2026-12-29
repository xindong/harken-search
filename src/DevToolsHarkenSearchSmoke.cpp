// src/DevToolsHarkenSearchSmoke.cpp
// Aris UI Component Gallery v2.1. Dev-only visual contract built as a
// delta over the existing Aris UI v1 baseline, HarkenSearchWidgets, HarkenSearchMetrics, and
// ThemeColorScheme baseline.
#ifdef AURA_BUILD_DIAGNOSTICS

#include "HarkenSearchWidgets.h"
#include "ui/TextInk.h"
#include "HarkenSearchIcons.h"
#include "HarkenSearchMetrics.h"
#include "Theme.h"
#include "../thirdparty/lucide/IconsLucide.h"
#include "imgui.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace aura::ui::dev {

namespace {

struct TokenSample {
    const char* name;
    ImVec4 color;
};

struct ProtoRow {
    const char* name;
    const char* tag;
    const char* length;
    const char* rate;
    bool selected;
};

struct GalleryState {
    int section = 0;
};

GalleryState& State() {
    static GalleryState s = [] {
        GalleryState initial;
#ifdef _WIN32
        char* section = nullptr;
        size_t sectionLen = 0;
        if (_dupenv_s(&section, &sectionLen, "AURO_UI_GALLERY_SECTION") == 0 &&
            section && section[0]) {
#else
        const char* section = std::getenv("AURO_UI_GALLERY_SECTION");
        if (section && section[0]) {
#endif
            const int parsed = std::atoi(section);
            if (parsed >= 0 && parsed <= 8) {
                initial.section = parsed;
            }
        }
#ifdef _WIN32
        std::free(section);
#endif
        return initial;
    }();
    return s;
}

ImVec4 WithAlpha(ImVec4 c, float alpha) {
    c.w = alpha;
    return c;
}

ImU32 U32(ImVec4 c) {
    return ImGui::ColorConvertFloat4ToU32(c);
}

const ProtoRow kProtoRows[] = {
    {"CA CONCERT HALL 02 Medium Audience Atmo 01 FRONT", "AMB", "00:00:14.48", "48000", false},
    {"CA CONCERT HALL 02 Medium Audience Atmo 01 REAR", "AMB", "00:00:14.48", "48000", false},
    {"CA CONCERT HALL 02 Medium Audience Applause 25 RF", "SFX", "00:00:24.78", "48000", false},
    {"CA CONCERT HALL 02 Medium Audience Applause 26 RF", "SFX", "00:01:25.19", "48000", true},
    {"CA CONCERT HALL 03 Medium Audience Applause 01 FF", "SFX", "00:00:12.28", "48000", false},
    {"CA CONCERT HALL 03 Medium Audience Applause 02 RE", "SFX", "00:00:03.84", "48000", false},
};

const char* const kInfoTabs[] = {
    "Metadata Summary",
    "Artwork",
    "Transfer History",
    "Play History"
};

void DrawPrototypeWaveBars(ImVec2 origin, float width, float centerY, int bars, ImU32 color) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < bars; ++i) {
        const float x = origin.x + width * (static_cast<float>(i) / static_cast<float>(bars - 1));
        const float amp = std::sin(static_cast<float>(i) * 0.41f) * 0.45f +
                          std::sin(static_cast<float>(i) * 0.13f) * 0.25f;
        const float span = 6.0f + (amp + 0.8f) * 9.0f;
        dl->AddLine(ImVec2(x, centerY - span), ImVec2(x, centerY + span), color, 1.0f);
    }
}

void TextMuted(const char* text) {
    const auto& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_Text, th.resultsSecondaryText);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void SectionTitle(const char* title, const char* note = nullptr) {
    const auto& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_Text, th.resultsText);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    if (note && note[0]) {
        ImGui::SameLine();
        TextMuted(note);
    }
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(
        ImVec2(p.x, p.y + 2.0f),
        ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y + 2.0f),
        U32(WithAlpha(th.chromeBorder, 0.65f)), 1.0f);
    ImGui::Dummy(ImVec2(1.0f, 10.0f));
}

enum class SpecState { Default, Hover, Active, Disabled, Focused };
enum class SpecButtonVariant { Primary, Secondary, Ghost, Danger };

void BeginPrototypePanel(const char* id, const char* title, const char* note, ImVec2 size,
                         ImGuiWindowFlags flags = 0) {
    const auto& th = ThemeColors::current();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, th.dialogPanelBG);
    ImGui::BeginChild(id, size, true, flags);
    ImGui::TextUnformatted(title);
    if (note && note[0]) {
        ImGui::SameLine();
        TextMuted(note);
    }
    Divider(DividerVariant::Subtle);
}

void EndPrototypePanel() {
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void DrawPrototypeTopChrome() {
    const auto& th = ThemeColors::current();
    BeginPrototypePanel("proto-top-chrome", "Top Chrome", "authoritative ImGui shell, React is reference-only",
                        ImVec2(0.0f, 110.0f), ImGuiWindowFlags_NoScrollbar);
    ImGui::PushStyleColor(ImGuiCol_Text, th.resultsSecondaryText);
    ImGui::TextUnformatted("Harken Search - Auro2 Internal Prototype (108761 files)");
    ImGui::PopStyleColor();

    const char* menus[] = {"File", "Edit", "View", "Database", "Playlist", "Tools", "Settings", "Help"};
    for (int i = 0; i < static_cast<int>(sizeof(menus) / sizeof(menus[0])); ++i) {
        if (i > 0) ImGui::SameLine();
        ButtonOptions menuBtn;
        menuBtn.variant = ButtonVariant::Ghost;
        menuBtn.size = ButtonSize::Sm;
        Button(menus[i], menuBtn);
    }

    ImGui::Spacing();
    ButtonOptions primary;
    primary.variant = ButtonVariant::PrimarySearch;
    primary.size = ButtonSize::Md;
    Button("Search", primary);
    ImGui::SameLine();
    ButtonOptions secondary;
    secondary.variant = ButtonVariant::Secondary;
    Button("Database", secondary);
    ImGui::SameLine();
    Button("Playlists", secondary);
    ImGui::SameLine();
    Button("Scan", secondary);
    ImGui::SameLine();
    Button("Refresh", secondary);
    ImGui::SameLine();
    TextMuted("Dense workstation chrome: menu + search + mode routing");
    EndPrototypePanel();
}

void DrawPrototypeSidebar() {
    BeginPrototypePanel("proto-sidebar", "Left Sidebar", "rail + related paths + folders",
                        ImVec2(250.0f, 0.0f));
    ImGui::BeginChild("proto-sidebar-rail", ImVec2(28.0f, 0.0f), false);
    const char* rail[] = {"O", "F", "T", "S", "G", "P"};
    for (int i = 0; i < static_cast<int>(sizeof(rail) / sizeof(rail[0])); ++i) {
        ImGui::PushID(i);
        ButtonOptions icon;
        icon.variant = (i == 0) ? ButtonVariant::PrimarySearch : ButtonVariant::Ghost;
        icon.size = ButtonSize::Sm;
        Button(rail[i], icon);
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("proto-sidebar-stack", ImVec2(0.0f, 0.0f), false);
    if (BeginPanel("proto-related", PanelVariant::Inset, 0.0f, 118.0f)) {
        ImGui::TextUnformatted("Related Paths");
        Divider(DividerVariant::Subtle);
        TextMuted("H:");
        ImGui::TextUnformatted("Audiences");
        ImGui::TextUnformatted("CONCERT HALL");
        EndPanel();
    }

    ImGui::Spacing();
    if (BeginPanel("proto-folders", PanelVariant::Inset, 0.0f, 0.0f)) {
        ImGui::TextUnformatted("Folders");
        Divider(DividerVariant::Subtle);
        TextMuted("H:");
        ImGui::BulletText("Sound Effect");
        ImGui::BulletText("BoomLibrary");
        ImGui::BulletText("Crowds Concert Audiences");
        ImGui::BulletText("CONCERT HALL");
        EndPanel();
    }
    ImGui::EndChild();
    EndPrototypePanel();
}

void DrawPrototypeResultTable() {
    const auto& th = ThemeColors::current();
    BeginPrototypePanel("proto-browser", "Center Browser", "breadcrumb + view header + dense rows",
                        ImVec2(0.0f, 0.0f));
    TextMuted("Folder");
    ImGui::SameLine();
    ImGui::TextUnformatted("H: > Sound Effect > BoomLibrary > Crowds Concert Audiences > CONCERT HALL");
    Divider(DividerVariant::Subtle);

    ButtonOptions active;
    active.variant = ButtonVariant::PrimarySearch;
    active.size = ButtonSize::Sm;
    Button("All Files (108761)", active);
    ImGui::SameLine();
    ButtonOptions ghost;
    ghost.variant = ButtonVariant::Ghost;
    ghost.size = ButtonSize::Sm;
    Button("+", ghost);
    ImGui::SameLine();
    TextMuted("Waveform column stays first-class in Auro2");

    ImGui::Spacing();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + 26.0f), U32(th.resultsHeaderBG), 0.0f);
    dl->AddRect(p, ImVec2(p.x + w, p.y + 26.0f), U32(WithAlpha(th.chromeBorder, 0.5f)), 0.0f);
    dl->AddText(ImVec2(p.x + 8.0f, p.y + 6.0f), U32(th.resultsSecondaryText), "Filename");
    dl->AddText(ImVec2(p.x + w * 0.60f, p.y + 6.0f), U32(th.resultsSecondaryText), "Waveform");
    dl->AddText(ImVec2(p.x + w * 0.78f, p.y + 6.0f), U32(th.resultsSecondaryText), "Length");
    dl->AddText(ImVec2(p.x + w * 0.90f, p.y + 6.0f), U32(th.resultsSecondaryText), "Rate");
    ImGui::Dummy(ImVec2(w, 26.0f));

    for (int i = 0; i < static_cast<int>(sizeof(kProtoRows) / sizeof(kProtoRows[0])); ++i) {
        const ProtoRow& row = kProtoRows[i];
        ImVec2 rowPos = ImGui::GetCursorScreenPos();
        const float rowH = 24.0f;
        ImGui::InvisibleButton(row.name, ImVec2(w, rowH));
        ImVec4 bg = row.selected ? WithAlpha(th.controlAccent, 0.18f)
                                 : ((i % 2 == 0) ? WithAlpha(th.resultsText, 0.02f) : WithAlpha(th.resultsText, 0.0f));
        dl->AddRectFilled(rowPos, ImVec2(rowPos.x + w, rowPos.y + rowH), U32(bg), 0.0f);
        if (row.selected) {
            dl->AddRectFilled(rowPos, ImVec2(rowPos.x + 3.0f, rowPos.y + rowH), U32(th.controlAccent), 0.0f);
        }
        dl->AddText(ImVec2(rowPos.x + 8.0f, rowPos.y + 5.0f), U32(row.selected ? th.resultsText : th.resultsSecondaryText), row.name);
        DrawPrototypeWaveBars(ImVec2(rowPos.x + w * 0.60f, rowPos.y), w * 0.12f, rowPos.y + rowH * 0.5f, 18,
                              U32(WithAlpha(th.waveformColor, 0.82f)));
        dl->AddText(ImVec2(rowPos.x + w * 0.78f, rowPos.y + 5.0f), U32(th.resultsSecondaryText), row.length);
        dl->AddText(ImVec2(rowPos.x + w * 0.90f, rowPos.y + 5.0f), U32(th.resultsSecondaryText), row.rate);
    }
    EndPrototypePanel();
}

void DrawPrototypeInfoPanel() {
    const auto& th = ThemeColors::current();
    BeginPrototypePanel("proto-info", "Right Info", "summary + tabs + artwork/info cards",
                        ImVec2(320.0f, 0.0f));
    ImGui::TextUnformatted("Concert Hall Audience Set");
    TextMuted("Boom Library Crowds, Audience / Concert Hall, preview ready");
    Divider(DividerVariant::Subtle);

    for (int i = 0; i < static_cast<int>(sizeof(kInfoTabs) / sizeof(kInfoTabs[0])); ++i) {
        if (i > 0) ImGui::SameLine();
        ButtonOptions tab;
        tab.variant = (i == 1) ? ButtonVariant::PrimarySearch : ButtonVariant::Secondary;
        tab.size = ButtonSize::Sm;
        Button(kInfoTabs[i], tab);
    }

    ImGui::Spacing();
    if (BeginPanel("proto-artwork", PanelVariant::Inset, 0.0f, 160.0f)) {
        ImGui::TextUnformatted("Artwork");
        Divider(DividerVariant::Subtle);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float tileW = 86.0f;
        const float tileH = 64.0f;
        const char* tiles[] = {"Brussels Hall", "Titan", "Momentum", "Backstreet", "Forest", "Neon"};
        for (int i = 0; i < static_cast<int>(sizeof(tiles) / sizeof(tiles[0])); ++i) {
            const int col = i % 3;
            const int row = i / 3;
            const float x = p.x + col * (tileW + 8.0f);
            const float y = p.y + row * (tileH + 8.0f);
            ImVec4 base = (i % 2 == 0) ? th.controlAccent : th.dialogPanelBG;
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + tileW, y + tileH), U32(WithAlpha(base, 0.28f)), 4.0f);
            dl->AddRect(ImVec2(x, y), ImVec2(x + tileW, y + tileH), U32(WithAlpha(th.chromeBorder, 0.75f)), 4.0f);
            dl->AddText(ImVec2(x + 6.0f, y + 8.0f), U32(th.resultsText), "SFX");
            dl->AddText(ImVec2(x + 6.0f, y + tileH - 18.0f), U32(th.resultsText), tiles[i]);
        }
        ImGui::Dummy(ImVec2(0.0f, 144.0f));
        EndPanel();
    }

    ImGui::Spacing();
    if (BeginPanel("proto-metadata", PanelVariant::Inset, 0.0f, 0.0f)) {
        ImGui::TextUnformatted("Metadata Summary");
        Divider(DividerVariant::Subtle);
        TextMuted("Name");
        ImGui::SameLine(110.0f);
        ImGui::TextUnformatted("CA CONCERT HALL 02 Medium Audience Applause 26 RF");
        TextMuted("Format");
        ImGui::SameLine(110.0f);
        ImGui::TextUnformatted("WAV");
        TextMuted("Sample Rate");
        ImGui::SameLine(110.0f);
        ImGui::TextUnformatted("48000");
        TextMuted("Tags");
        ImGui::SameLine(110.0f);
        ImGui::TextUnformatted("Audience, Concert Hall, Medium, Applause");
        EndPanel();
    }
    EndPrototypePanel();
}

void DrawPrototypeTransport() {
    BeginPrototypePanel("proto-transport", "Transport Strip", "time + playback + progress + mode",
                        ImVec2(0.0f, 70.0f), ImGuiWindowFlags_NoScrollbar);
    ImGui::TextUnformatted("00:00:03.18");
    ImGui::SameLine(120.0f);
    ButtonOptions ghost;
    ghost.variant = ButtonVariant::Ghost;
    ghost.size = ButtonSize::Sm;
    Button("Play", ghost);
    ImGui::SameLine();
    Button("Prev", ghost);
    ImGui::SameLine();
    Button("Next", ghost);
    ImGui::SameLine();
    Button("Loop", ghost);
    ImGui::SameLine(360.0f);
    TextMuted("24%  |  ST  |  NORM  |  L R Loop");
    EndPrototypePanel();
}

void DrawPrototypeWaveStage() {
    const auto& th = ThemeColors::current();
    BeginPrototypePanel("proto-wave-stage", "Waveform Stage", "bottom audition surface remains visible in shell",
                        ImVec2(0.0f, 176.0f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = 112.0f;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(th.frameBgBase), 2.0f);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(WithAlpha(th.chromeBorder, 0.8f)), 2.0f);
    for (int i = 0; i < 11; ++i) {
        const float x = p.x + (w * static_cast<float>(i) / 10.0f);
        dl->AddLine(ImVec2(x, p.y), ImVec2(x, p.y + h), U32(WithAlpha(th.resultsSecondaryText, 0.14f)), 1.0f);
    }
    DrawPrototypeWaveBars(ImVec2(p.x + 12.0f, p.y), w - 24.0f, p.y + 48.0f, 96, U32(WithAlpha(th.waveformColor, 0.88f)));
    dl->AddRectFilled(ImVec2(p.x + w * 0.34f, p.y + 10.0f), ImVec2(p.x + w * 0.57f, p.y + 82.0f),
                      U32(WithAlpha(th.controlAccent, 0.16f)), 0.0f);
    dl->AddLine(ImVec2(p.x + w * 0.59f, p.y + 8.0f), ImVec2(p.x + w * 0.59f, p.y + 90.0f), U32(th.controlAccent), 1.0f);
    const float meterY = p.y + 92.0f;
    dl->AddRectFilled(ImVec2(p.x + 12.0f, meterY), ImVec2(p.x + w - 12.0f, meterY + 10.0f), U32(th.meterBg), 1.0f);
    dl->AddRectFilled(ImVec2(p.x + 12.0f, meterY), ImVec2(p.x + 12.0f + (w - 24.0f) * 0.71f, meterY + 10.0f), U32(th.meterBase), 1.0f);
    dl->AddRectFilled(ImVec2(p.x + 12.0f + (w - 24.0f) * 0.71f, meterY), ImVec2(p.x + 12.0f + (w - 24.0f) * 0.88f, meterY + 10.0f), U32(th.meterWarning), 1.0f);
    dl->AddRectFilled(ImVec2(p.x + 12.0f + (w - 24.0f) * 0.88f, meterY), ImVec2(p.x + 12.0f + (w - 24.0f) * 0.97f, meterY + 10.0f), U32(th.meterClip), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, h + 18.0f));
    TextMuted("ST");
    ImGui::SameLine();
    TextMuted("-70  -70");
    ImGui::SameLine(160.0f);
    TextMuted("Waveform is kept as a first-class shell region, not hidden behind later migration.");
    EndPrototypePanel();
}

void DrawPrototypeStatusBar() {
    BeginPrototypePanel("proto-status", "Status Bar", "database state + current file + transfer action",
                        ImVec2(0.0f, 58.0f), ImGuiWindowFlags_NoScrollbar);
    ImGui::TextUnformatted("Database 108761 files");
    ImGui::SameLine(220.0f);
    TextMuted("Current: CA CONCERT HALL 02 Medium Audience Applause 26 RF");
    ImGui::SameLine();
    ButtonOptions action;
    action.variant = ButtonVariant::PrimaryTransfer;
    action.size = ButtonSize::Sm;
    Button("Send to REAPER", action);
    EndPrototypePanel();
}

void DrawAuro2ShellPrototype() {
    SectionTitle("Harken Search Window Template", "one reusable standalone module window");
    TextMuted("This is the baseline independent window shell for future modules.");
    TextMuted("Keep the structure, then swap the inner business content per module.");
    ImGui::Spacing();

    DrawPrototypeTopChrome();
    ImGui::Spacing();

    const float mainHeight = 360.0f;
    const float leftWidth = 250.0f;
    const float rightWidth = 320.0f;
    const float gap = 8.0f;
    const float totalWidth = ImGui::GetContentRegionAvail().x;
    const float centerWidth = std::max(280.0f, totalWidth - leftWidth - rightWidth - gap * 2.0f);
    DrawPrototypeSidebar();
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginChild("proto-center-stack", ImVec2(centerWidth, mainHeight), false, ImGuiWindowFlags_NoScrollbar);
    DrawPrototypeResultTable();
    ImGui::EndChild();
    ImGui::SameLine(0.0f, gap);
    DrawPrototypeInfoPanel();

    ImGui::Spacing();
    DrawPrototypeTransport();
    ImGui::Spacing();
    DrawPrototypeWaveStage();
    ImGui::Spacing();
    DrawPrototypeStatusBar();
}

} // anonymous namespace

void DrawHarkenSearchSmokeWindow(bool* open) {
    if (!open || !*open) return;

    const auto& th = ThemeColors::current();
    ImGui::SetNextWindowSize(ImVec2(1180, 860), ImGuiCond_FirstUseEver);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, th.mainWindowBG);
    if (!ImGui::Begin("Harken Search Window Template Prototype", open)) {
        ImGui::PopStyleColor();
        ImGui::End();
        return;
    }

    ImGui::TextUnformatted("Harken Search Window Template Prototype");
    ImGui::SameLine();
    TextMuted("F9 dev-only shell authority; template baseline for standalone ImGui windows");
    Divider(DividerVariant::Strong);
    DrawAuro2ShellPrototype();

    ImGui::End();
    ImGui::PopStyleColor();
}

}

#endif // AURA_BUILD_DIAGNOSTICS
