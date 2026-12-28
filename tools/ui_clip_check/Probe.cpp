// The driver supplies a new, disposable profile for each native window. This
// recorder never opens a database or sends input to another process.
#include "Probe.h"
#include "SettingsDialogState.h"
#include "ui/UiScale.h"
#include "ui/TextInk.h"
#include "nlohmann_json.hpp"
#include "../../thirdparty/stb_image_write.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <GL/gl.h>
#else
#include <OpenGL/gl.h>
#endif

namespace ui_clip {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
namespace settings = harken::settings;

const char* Mode() { return std::getenv("HARKEN_UI_CLIP_MODE"); }
bool Is(const char* mode) { return Mode() && std::strcmp(mode, Mode()) == 0; }
// Preserve the original results layout. Capture the independent status bar
// in a second native frame, then restore the waveform before settings.
constexpr int kResults = -2;
constexpr int kStatus = -1;
struct Run {
    fs::path out;
    int pageIndex = kResults;
    bool waveformVisible = false;
    int settling = 0;
    bool complete = false;
    std::vector<int> pages;
    Json frame, frames = Json::array();
    std::string field;
    ImGuiWindow* body = nullptr;
    ImGuiWindow* dialog = nullptr;
    std::vector<float> targets;
    bool followUp = false;
} run;

Json Box(const ImRect& r) { return {r.Min.x, r.Min.y, r.Max.x, r.Max.y}; }
Json At(ImVec2 a, ImVec2 size) { return {a.x, a.y, a.x + size.x, a.y + size.y}; }
Json Last() { return Box({ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}); }
bool Listing() { return !run.frame.is_null() && run.pageIndex == kResults; }
bool InDialog() { return !run.frame.is_null() && run.pageIndex >= 0; }

Json& Control(const std::string& id, const Json& box) {
    auto* w = ImGui::GetCurrentWindowRead();
    const char* region = std::strstr(w->Name, "SettingsBody") ? "SettingsBody" :
                         std::strstr(w->Name, "SettingsNavigation") ? "SettingsNavigation" : "fixed";
    if (std::strcmp(region, "SettingsBody") == 0) run.body = w;
    auto& items = run.frame["controls"];
    items.push_back({{"id", id}, {"box", box}, {"region", region},
                     {"clip", Box(w->InnerClipRect)}, {"scrollX", w->ScrollMax.x},
                     {"scrollLeft", w->Scroll.x}, {"scroll", w->ScrollMax.y}, {"scrollY", w->Scroll.y}});
    return items.back();
}

bool WritePng(const fs::path& file, int width, int height) {
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) return false;
    const int stride = width * 3;
    std::vector<unsigned char> rgb(static_cast<size_t>(stride) * height);
    GLint alignment, buffer;
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_READ_BUFFER, &buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    glReadBuffer(buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    // GL starts at the bottom. Reverse rows without changing stb's global flip flags.
    std::ofstream out(file, std::ios::binary);
    const auto write = [](void* ctx, void* bytes, int count) {
        static_cast<std::ofstream*>(ctx)->write(static_cast<const char*>(bytes), count);
    };
    const int ok = stbi_write_png_to_func(write, &out, width, height, 3,
                                          rgb.data() + (height - 1) * stride, -stride);
    out.close();
    return ok && !out.fail();
}
} // namespace

bool MinimumWindow() { return Is("min"); }

#ifdef _WIN32
void PrepareWindow(void* handle) {
    static bool once = false;
    if (!Mode() || once) return;
    once = true;
    HWND hwnd = static_cast<HWND>(handle);
    // Win32 has no app-specific ptMinTrackSize. Use the same minimum client
    // area as Cocoa, and the actual 1600 x 900 initial outer size otherwise.
    ShowWindow(hwnd, SW_RESTORE);
    RECT r{0, 0, 1600, 900};
    if (MinimumWindow()) {
        r = {0, 0, 880, 560};
        AdjustWindowRectEx(&r, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)),
                           FALSE, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)));
    }
    SetWindowPos(hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}
#endif

void Begin(AppState& state) {
    if (!Mode() || run.complete || !state.database.isOpen()) return;
    if (run.out.empty()) {
        const auto dir = fs::u8path(g_appSettingsPathUtf8).parent_path();
        if (!fs::is_regular_file(dir / "clip-check.request") ||
            fs::u8path(state.database.getMainDbPath()).lexically_normal() !=
                (dir / "Database" / "clip-check.db").lexically_normal()) return;
        run.out = dir / "frames";
        fs::create_directories(run.out);
    }
    if (run.pageIndex == kStatus && run.settling == 0) {
        run.waveformVisible = state.panelWaveform.visible;
        state.panelWaveform.visible = false;
    }
    if (run.pageIndex >= 0 && run.settling == 0 && !run.followUp) {
        if (run.pageIndex == 0) {
            state.panelWaveform.visible = run.waveformVisible;
            state.showSettingsDialog = true;
        } else {
            auto& editor = settings::SettingsEditor();
            editor.page = static_cast<settings::Page>(run.pages.at(run.pageIndex));
            editor.scrollToTop = true;
            editor.focusId.clear();
        }
    }
    // Wait out docking, scrollbar feedback, font uploads and the initial search.
    if (++run.settling < (run.pageIndex == kResults ? 15 : 5)) return;
    if (!Is("bootstrap") && state.searchResults.size() < 3 && run.pageIndex < 0 && run.settling < 180)
        return;
    auto* v = ImGui::GetMainViewport();
    run.frame = {{"page", run.pageIndex == kResults ? "results" : run.pageIndex == kStatus ? "status" : "missing-settings"},
                 {"scale", state.settings.uiScalePercent}, {"uiScale", aura::ui::dpi::InterfaceScale()},
                 {"dpi", ImGui::GetStyle().FontScaleDpi}, {"language", static_cast<int>(g_currentLanguage)},
                 {"viewport", At(v->Pos, v->Size)}, {"frame", ImGui::GetFrameCount()},
                 {"controls", Json::array()}};
}

void StatusText(const char* id, const char* format, ...) {
    if (run.pageIndex != kStatus || run.frame.is_null()) return;
    const auto* w = ImGui::GetCurrentWindowRead();
    run.frame["window"] = At(w->Pos, w->Size);
    run.frame["inner"] = Box(w->InnerClipRect);
    auto& items = run.frame["controls"];
    const auto* dl = ImGui::GetWindowDrawList();
    items.push_back({{"id", id}, {"box", Last()},
                     {"clip", Box(ImRect(dl->GetClipRectMin(), dl->GetClipRectMax()))}});
    auto& item = items.back();
    // Same formatting and font as the preceding Text/TextUnformatted call.
    // Measure before clipping, even when ImGui discarded the whole item.
    va_list args;
    va_start(args, format);
    const char *begin, *end;
    ImFormatStringToTempBufferV(&begin, &end, format, args);
    va_end(args);
    const std::string label(begin, end);
    item["label"] = label;
    item["fontSize"] = ImGui::GetFontSize();
    const auto ink = aura::ui::TextInk::Measure(label.data(), label.data() + label.size());
    const ImVec2 origin = ImTrunc(ImGui::GetItemRectMin());
    if (ink.visible)
        item["ink"] = {origin.x + ink.minX, origin.y + ink.minY,
                       origin.x + ink.maxX, origin.y + ink.maxY};
}

void Results(float pitch, std::size_t rows) {
    if (!Listing()) return;
    run.frame["pitch"] = pitch;
    run.frame["rows"] = rows;
    run.frame["available"] = At(ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail());
    run.frame["panel"] = Box(ImGui::GetCurrentWindowRead()->InnerClipRect);
}

void Column(int index, const char* name, ImVec2 pos) {
    if (!Listing() || !(ImGui::TableGetColumnFlags(index) & ImGuiTableColumnFlags_IsVisible)) return;
    const auto& col = ImGui::GetCurrentTable()->Columns[index];
    const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const auto size = ImGui::CalcTextSize(name, nullptr, true);
    auto& c = Control("heading." + std::to_string(index), {col.MinX, min.y, col.MaxX, max.y});
    c["label"] = name;
    c["text"] = At(pos, size);
    c["region"] = "ResultsColumns";
    c["ellipsis"] = true; // TableHeader uses RenderTextEllipsis.
}

void FirstRow(float y, float height) {
    if (!Listing()) return;
    const auto& r = ImGui::GetCurrentTable()->InnerClipRect;
    run.frame["first"] = {r.Min.x, y, r.Max.x, y + height};
}

void FileName(const char* name, ImVec2 pos, float width, float height, bool wrap) {
    if (!Listing()) return;
    auto& c = Control("file-name", At(pos, {width, height}));
    c["label"] = name;
    const float wrapWidth = width > 12.f ? width - 6.f : width;
    c["text"] = At(pos, ImGui::CalcTextSize(name, nullptr, false, wrap ? wrapWidth : -1.f));
    c["region"] = "ResultsRows";
    c["ellipsis"] = wrap; // Only the final wrapped line can elide a name.
}

void TableBody(const ImRect& body) {
    if (!Listing()) return;
    const auto& table = *ImGui::GetCurrentTable();
    run.frame["table"] = Box(table.OuterRect);
    run.frame["body"] = Box(body);
    run.frame["inner"] = Box(table.InnerClipRect);
}

void Dialog(int page) {
    if (!InDialog()) return;
    run.dialog = ImGui::GetCurrentWindowRead();
    run.field.clear();
    run.frame["page"] = "settings." + std::to_string(page);
    run.frame["window"] = At(ImGui::GetWindowPos(), ImGui::GetWindowSize());
}

void Navigation(int page, const char* label, ImVec2 pos, ImVec2 extent, ImVec4 clip) {
    if (!InDialog()) return;
    if (run.pageIndex == 0 && !run.followUp) run.pages.push_back(page);
    auto& c = Control("nav." + std::to_string(page), Last());
    c["label"] = label;
    c["text"] = At(pos, extent);
    c["labelBox"] = {clip.x, clip.y, clip.z, clip.w};
}

void Item(const std::string& id) {
    if (!InDialog() || id.rfind("nav-", 0) == 0) return; // recorded with its wrapped caption
    if (id == "ext-ai-page") return; // page marker observes a zero-width spacer, not a widget
    auto& items = run.frame["controls"];
    if (!items.empty() && items.back().contains("action") && items.back()["box"] == Last()) {
        // Prefer the named field when an action was also observed by the editor.
        items.back()["id"] = id;
        items.back().erase("action");
        return;
    }
    Control(id, Last());
}

void Combo(const char* text, ImVec2 pos, ImVec2 size, float right) {
    if (!InDialog()) return;
    auto& c = Control("value." + run.field, Last());
    c["label"] = text;
    c["labelBox"] = {pos.x, ImGui::GetItemRectMin().y, right, ImGui::GetItemRectMax().y};
    c["ellipsis"] = size.x > right - pos.x;
    pos.x += (std::max)(0.f, (right - pos.x - size.x) * .5f);
    c["text"] = At(pos, size);
}

void FieldLabel(const std::string& id, const char* label, float right) {
    if (!InDialog()) return;
    run.field = id;
    const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto& c = Control("label." + id, {a.x, a.y, ImGui::GetWindowPos().x + right - ImGui::GetScrollX(), b.y});
    c["label"] = label;
    // TextEx rounds the layout item up to an integer. Preserve it as evidence
    // but compare the unrounded glyph advances with the fractional wrap limit.
    const float wrapWidth = ImGui::CalcWrapWidthForPos(a, right);
    c["layoutItem"] = Last();
    c["text"] = At(a, ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, wrapWidth, label));
}

const char* DoneLabel(const char* original) {
    return Is("long-label") ? "Unreasonably long translation for the settings confirmation button" : original;
}

void Action(const char* label) {
    if (!InDialog() || !run.dialog || !label) return;
    auto* w = ImGui::GetCurrentWindowRead();
    if (w != run.dialog && !ImGui::IsWindowChildOf(w, run.dialog, false, false)) return;
    const auto* end = ImGui::FindRenderedTextEnd(label);
    if (end == label) return; // icon-only button
    const auto& style = ImGui::GetStyle();
    const ImRect box(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    const auto pos = aura::ui::TextInk::LabelOrigin(box, label, style.ButtonTextAlign, style.FramePadding);
    const auto ink = aura::ui::TextInk::Measure(label, end);
    auto& c = Control("button." + std::to_string(ImGui::GetItemID()), Box(box));
    c["action"] = true;
    c["label"] = std::string(label, end);
    c["text"] = {pos.x + ink.minX, pos.y + ink.minY, pos.x + ink.maxX, pos.y + ink.maxY};
}

// Revisit offscreen overflow inside the same popup. This is evidence selection
// only: Python still evaluates every measured item, including the initial frame.
static void FindDetailViews() {
    if (!run.body || run.body->ScrollMax.y <= 0) return;
    const auto& clip = run.body->InnerClipRect;
    for (const auto& item : run.frame["controls"]) {
        if (item["region"] != "SettingsBody") continue;
        const auto& box = item["box"];
        const float top = box[1], bottom = box[3];
        const bool wide = box[0].get<float>() < clip.Min.x - .5f || box[2].get<float>() > clip.Max.x + .5f;
        const bool label = item.contains("text") && item["id"].get<std::string>().rfind("label.", 0) == 0 &&
            item["text"][2].get<float>() > box[2].get<float>() + .5f;
        if ((!wide && !label) || (top >= clip.Min.y && bottom <= clip.Max.y)) continue;
        const float offset = (std::max)(0.0f, (clip.GetHeight() - (bottom - top)) * .5f);
        const float target = std::clamp(run.body->Scroll.y + top - clip.Min.y - offset, 0.f, run.body->ScrollMax.y);
        if (std::none_of(run.targets.begin(), run.targets.end(),
                         [=](float other) { return std::abs(other - target) < 2.f; }))
            run.targets.push_back(target);
    }
}

bool Presented(int width, int height) {
    if (run.frame.is_null() || run.complete || run.frame["frame"] != ImGui::GetFrameCount()) return false;
    if (!Is("bootstrap")) {
        const auto image = std::to_string(run.frames.size()) + ".png";
        if (InDialog() && !run.followUp) FindDetailViews();
        run.frame["detail"] = run.followUp;
        run.frame["pixels"] = {width, height};
        if (WritePng(run.out / image, width, height)) run.frame["image"] = image;
        run.frames.push_back(std::move(run.frame));
    }
    run.frame = nullptr;
    run.dialog = nullptr;
    run.settling = 0;
    run.followUp = !run.targets.empty();
    if (run.followUp) {
        ImGui::SetScrollY(run.body, run.targets.back());
        run.targets.pop_back();
        return false;
    }
    run.body = nullptr;
    if (!Is("bootstrap") && ++run.pageIndex < (std::max)(1, static_cast<int>(run.pages.size()))) return false;
    std::ofstream output(run.out / "frames.json");
    output << Json{{"pages", run.pages}, {"frames", run.frames}}.dump(1);
    output.close();
    run.complete = true;
    return true;
}
} // namespace ui_clip
