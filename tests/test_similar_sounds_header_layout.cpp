#include "SimilarSoundsHeaderLayout.h"
#include "imgui_internal.h"

#include <cmath>
#include <cstdio>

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
    explicit Fixture(float width, float scale) : width(width), scale(scale) {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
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
            const auto buttonSize = [&](const char* label) {
                const auto text = ImGui::CalcTextSize(label);
                const auto padding = ImGui::GetStyle().FramePadding;
                return ImVec2(text.x + 2.0f * padding.x, text.y + 2.0f * padding.y);
            };
            const auto searchSize = buttonSize("Find similar");
            const auto moreSize = buttonSize("More");
            panel::DrawHeader(available, 160 * scale, searchSize.x, moreSize.x,
                [&](float referenceWidth) {
                    ImGui::Dummy(ImVec2(referenceWidth, searchSize.y));
                    frame.reference = LastItemRect();
                },
                [&] {
                    ImGui::Button("Find similar", searchSize);
                    frame.search = LastItemRect();
                },
                [&] {
                    panel::DrawDisclosure(expanded, "More", "More", moreSize, ImGui::Button);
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
} // namespace

int main() {
    for (const auto& test : {ImVec2(760, 1), ImVec2(290, 1), ImVec2(220, 2)}) {
        if (!CheckLayout(test.x, test.y, test.x == 760)) {
            std::fprintf(stderr, "Similar header test failed at %.0fpx and %.0f%%\n", test.x, test.y * 100);
            return 1;
        }
    }
    std::puts("Similar Sounds: default/expanded columns, narrow layout and disclosure lifecycle passed");
    return 0;
}
