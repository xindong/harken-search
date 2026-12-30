#include "SimilarSoundsHeaderLayout.h"
#include "imgui_internal.h"

#include <cmath>
#include <cstdio>
#include <array>

namespace {
namespace panel = aura::ui::similar;

struct Frame {
    ImRect available;
    ImRect reference;
    ImRect search;
    ImRect more;
    int columns = 0;
};

ImRect LastItemRect() {
    return {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
}

struct Fixture {
    explicit Fixture(float width, float scale, float fontPx = 13.0f) : width(width), scale(scale) {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        ImFontConfig config;
        config.SizePixels = fontPx;
        io.Fonts->AddFontDefault(&config);
        io.Fonts->Build();
        ImGui::GetStyle().ScaleAllSizes(scale);
        ImGui::GetStyle().FontScaleMain = scale;
    }

    ~Fixture() { ImGui::DestroyContext(); }

    Frame Draw(bool visible = true) {
        ImGui::NewFrame();
        Frame frame;
        panel::ResetDisclosureOnClose(visible, expanded);
        if (visible) {
            ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(width, 420), ImGuiCond_Always);
            ImGui::Begin("Similar Sounds fixture");
            const auto start = ImGui::GetCursorScreenPos();
            const float available = ImGui::GetContentRegionAvail().x;
            frame.available = ImRect(start, ImVec2(start.x + available, start.y + 420.0f));
            const auto sizes = panel::MeasureHeaderActions(available, false, "Find similar", "Find");
            panel::DrawHeader(available, 160 * scale, sizes.actionSize.x, sizes.settingsSize.x,
                [&](float referenceWidth) {
                    ImGui::Dummy(ImVec2(referenceWidth, sizes.settingsSize.y));
                    frame.reference = LastItemRect();
                },
                [&] {
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, sizes.padding);
                    ImGui::Button(sizes.caption.c_str(), sizes.actionSize);
                    frame.search = LastItemRect();
                    ImGui::PopStyleVar();
                },
                [&] {
                    panel::DrawSettingsDisclosure(expanded, "Similar Sounds Settings", sizes.settingsSize,
                        [](const char* label, const ImVec2& size, bool) { return ImGui::Button(label, size); });
                    frame.more = LastItemRect();
                });
            if (ImGui::BeginTable("Results", panel::ResultColumnCount(expanded))) {
                frame.columns = ImGui::TableGetColumnCount();
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Example.wav");
                ImGui::EndTable();
            }
            ImGui::End();
        }
        ImGui::Render();
        return frame;
    }

    Frame ClickMore(ImRect more) {
        const auto point = more.GetCenter();
        ImGui::GetIO().AddMousePosEvent(point.x, point.y);
        Draw();
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        Draw();
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        return Draw();
    }

    bool expanded = false;
    float width;
    float scale;
};

bool InsideHorizontally(ImRect rect, ImRect area) {
    constexpr float tolerance = 1.0f; // ImGui rounds item coordinates to pixels.
    return rect.GetWidth() > 0 && rect.Min.x >= area.Min.x - tolerance &&
           rect.Max.x <= area.Max.x + tolerance;
}

bool CheckLayout(float width, float scale, bool expectOneRow) {
    Fixture fixture(width, scale);
    fixture.Draw();
    const Frame closed = fixture.Draw();
    const bool sameRow = std::abs(closed.search.Min.y - closed.more.Min.y) < 0.5f;
    if (closed.columns != 3 || sameRow != expectOneRow ||
        !InsideHorizontally(closed.reference, closed.available) ||
        !InsideHorizontally(closed.search, closed.available) ||
        !InsideHorizontally(closed.more, closed.available) ||
        closed.reference.Overlaps(closed.search) || closed.reference.Overlaps(closed.more) ||
        closed.search.Overlaps(closed.more))
        return false;

    const Frame open = fixture.ClickMore(closed.more);
    if (!fixture.expanded || open.columns != 5) return false;
    const Frame collapsed = fixture.ClickMore(open.more);
    if (fixture.expanded || collapsed.columns != 3) return false;

    fixture.ClickMore(collapsed.more);
    if (!fixture.expanded) return false;
    fixture.Draw(false);
    const Frame reopened = fixture.Draw();
    return !fixture.expanded && reopened.columns == 3;
}
// Match the 220 x 180 QA viewport, its 200% font and both outer insets.
bool CheckFirstPage(const char* sourceName, const char* action, const char* shortAction,
                    const char* settings, bool docked, float scale) {
    Fixture fixture(220, scale, 16.0f);
    int actionClicks = 0;
    bool captionFits = false;
    auto draw = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(220, 180), ImGuiCond_Always);
        ImGui::Begin("220 x 180 Similar Sounds", nullptr, ImGuiWindowFlags_NoScrollbar);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (docked ? 24.0f : 20.0f));
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const ImVec2 extent = ImGui::GetContentRegionAvail();
        const bool compact = panel::NeedsCompactHeader(extent, ImGui::GetFontSize(),
                                                        ImGui::GetFrameHeight());
        if (compact) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
        const auto sizes = panel::MeasureHeaderActions(extent.x, compact, action, shortAction);
        const auto text = ImGui::CalcTextSize(sizes.caption.c_str(), nullptr, true);
        captionFits = text.x + 2 * sizes.padding.x <= sizes.actionSize.x + 0.5f &&
            text.y + 2 * sizes.padding.y <= sizes.actionSize.y + 0.5f;
        if (scale == 1.0f) captionFits = captionFits && !sizes.shortened &&
            sizes.actionSize.x >= 96 && sizes.actionSize.y >= 36 && sizes.padding.x >= 16;
        Frame frame;
        frame.available = ImRect(start, ImVec2(start.x + extent.x, start.y + extent.y));
        panel::DrawHeader(extent.x, 160 * scale, sizes.actionSize.x, sizes.settingsSize.x,
            [&](float width) {
                ImGui::TextUnformatted(sourceName);
                ImGui::SameLine(0, 0);
                ImGui::Dummy(ImVec2(std::max(0.0f, width - ImGui::CalcTextSize(sourceName).x),
                                    ImGui::GetTextLineHeight()));
                frame.reference = ImRect(start, ImVec2(start.x + width,
                                                        start.y + ImGui::GetTextLineHeight()));
            },
            [&] {
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, sizes.padding);
                actionClicks += ImGui::Button(sizes.caption.c_str(), sizes.actionSize);
                frame.search = LastItemRect();
                ImGui::PopStyleVar();
            },
            [&] {
                panel::DrawSettingsDisclosure(fixture.expanded, settings, sizes.settingsSize,
                    [](const char* label, const ImVec2& size, bool) { return ImGui::Button(label, size); });
                frame.more = LastItemRect();
            }, compact);
        if (compact) ImGui::PopStyleVar();
        ImGui::End();
        ImGui::Render();
        return frame;
    };
    draw();
    const auto first = draw();
    const auto inside = [&](const ImRect& rect) {
        return InsideHorizontally(rect, first.available) && rect.GetHeight() > 0 &&
               rect.Min.y >= first.available.Min.y - 1.0f && rect.Max.y <= first.available.Max.y + 1.0f;
    };
    if (!captionFits || !inside(first.reference) || first.reference.GetWidth() < 100 || !inside(first.search) ||
        !inside(first.more) || first.reference.Overlaps(first.search) ||
        first.reference.Overlaps(first.more) || first.search.Overlaps(first.more))
        return false;

    const auto click = [&](const ImRect& rect) {
        const auto point = rect.GetCenter();
        ImGui::GetIO().AddMousePosEvent(point.x, point.y);
        draw();
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        draw();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        return draw();
    };
    const auto opened = click(first.more);
    if (!fixture.expanded || !inside(opened.search) || !inside(opened.more)) return false;
    click(opened.search);
    return actionClicks == 1;
}
} // namespace

int main() {
    for (const auto& test : {ImVec2(760, 1), ImVec2(290, 1), ImVec2(220, 2)}) {
        if (!CheckLayout(test.x, test.y, test.x == 760)) {
            std::fprintf(stderr, "Similar header test failed at %.0fpx and %.0f%%\n", test.x, test.y * 100);
            return 1;
        }
    }
    constexpr std::array<std::array<const char*, 8>, 3> labels{{
        {{"雨声.wav", "相似音效设置", "查找相似", "换一批", "取消", "查找", "换一批", "取消"}},
        {{"Rain.wav", "Similar Sounds Settings", "Find similar", "Next batch", "Cancel", "Find", "Next", "Cancel"}},
        {{"雨音.wav", "類似サウンドの設定", "類似を検索", "次の候補", "キャンセル", "検索", "次へ", "中止"}},
    }};
    for (const auto& language : labels) {
        for (const bool docked : {true, false}) {
            for (const float scale : {1.0f, 2.0f}) {
                for (int i = 2; i <= 4; ++i) {
                    if (!CheckFirstPage(language[0], language[i], language[i+3], language[1], docked, scale)) {
                        std::fprintf(stderr, "220x180/%.0f%% first page: %s, %s, docked=%d\n",
                                     scale*100, language[0], language[i], docked);
                        return 1;
                    }
                }
            }
        }
    }
    std::puts("Similar Sounds: disclosure and 36 shared-metrics geometry and click cases passed");
    return 0;
}
