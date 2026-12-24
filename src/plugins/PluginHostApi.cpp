// The abilities of sdk/include/harken_plugin.h, drawn and answered by Harken.
#include "plugins/PluginHost.h"

#include "SpectrogramColumnRenderer.h"
#include "TooltipHoverDelay.h"
#include "WaveformRegionEditor.h"
#include "platform/filesystem.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <unordered_set>

namespace harken::plugins {
namespace {

// nullptr when the call comes from another thread or, for drawing, at the wrong time.
Plugin* Caller(const HkHost* host) {
    if (!host) return nullptr;
    if (host->owner->OnUiThread()) return host->plugin;
    host->owner->services().Log(HK_LOG_ERROR, host->plugin->id + " called Harken from its own thread");
    return nullptr;
}

Plugin* Painter(const HkHost* host) {
    auto* plugin = Caller(host);
    return plugin && plugin->drawing ? plugin : nullptr;
}

Services& Of(const HkHost* host) { return host->owner->services(); }

std::int32_t Copy(const std::string& text, char* out, std::uint32_t cap) {
    if (out && cap) {
        auto size = std::min<std::size_t>(text.size(), cap - 1);
        while (size < text.size() && size > 0 && (text[size] & 0xC0) == 0x80) --size; // never half a character
        std::memcpy(out, text.data(), size);
        out[size] = 0;
    }
    return static_cast<std::int32_t>(text.size());
}

ImVec2 From(const HkRect& rect) { return {rect.x, rect.y}; }
ImVec2 To(const HkRect& rect) { return {rect.x + rect.w, rect.y + rect.h}; }

// Popups belong to the plugin, not to whatever window happens to be current.
struct Names {
    explicit Names(const Plugin& plugin) { ImGui::PushOverrideID(ImHashStr(plugin.id.c_str())); }
    ~Names() { ImGui::PopID(); }
};

/* look */

std::uint32_t Color(const HkHost* host, std::int32_t role, float opacity) {
    if (!Caller(host)) return 0;
    const auto color = Of(host).Color(role);
    const auto alpha = static_cast<float>(color >> IM_COL32_A_SHIFT & 0xFF) * std::clamp(opacity, 0.0f, 1.0f);
    return (color & ~IM_COL32_A_MASK) | static_cast<std::uint32_t>(alpha + 0.5f) << IM_COL32_A_SHIFT;
}

const char* Language(const HkHost* host) { return Caller(host) ? Of(host).Language() : "en"; }

const char* Text(const HkHost* host, const char* key) {
    auto* plugin = Caller(host);
    if (!plugin || !key) return "";
    auto found = plugin->texts.find(std::string_view(key));
    if (found == plugin->texts.end()) {
        Of(host).Log(HK_LOG_WARNING, plugin->id + ": locale/" + plugin->language + ".json has no \"" + key + '"');
        found = plugin->texts.emplace(key, key).first; // said once
    }
    return found->second.c_str();
}

float LineHeight(const HkHost* host) { return Caller(host) && host->owner->InFrame() ? ImGui::GetFrameHeight() : 0.0f; }

constexpr HkLook kLook{sizeof(HkLook), Color, Language, Text, LineHeight};

/* canvas */

void FillRects(const HkHost* host, const HkRect* rects, std::uint32_t count, std::uint32_t color, float rounding) {
    if (!Painter(host) || !rects || (color & IM_COL32_A_MASK) == 0) return;
    auto* draw = ImGui::GetWindowDrawList();
    if (rounding >= 0.5f) {
        for (std::uint32_t index = 0; index < count; ++index) draw->AddRectFilled(From(rects[index]), To(rects[index]), color, rounding);
        return;
    }
    // In batches: a waveform is thousands of rectangles every frame.
    while (count > 0) {
        const auto batch = std::min<std::uint32_t>(count, 4096);
        draw->PrimReserve(static_cast<int>(batch) * 6, static_cast<int>(batch) * 4);
        for (std::uint32_t index = 0; index < batch; ++index) draw->PrimRect(From(rects[index]), To(rects[index]), color);
        rects += batch;
        count -= batch;
    }
}

void Outline(const HkHost* host, HkRect rect, std::uint32_t color, float thickness, float rounding) {
    if (Painter(host)) ImGui::GetWindowDrawList()->AddRect(From(rect), To(rect), color, rounding, 0, thickness);
}

void Line(const HkHost* host, float x1, float y1, float x2, float y2, std::uint32_t color, float thickness) {
    if (Painter(host)) ImGui::GetWindowDrawList()->AddLine({x1, y1}, {x2, y2}, color, thickness);
}

void Circle(const HkHost* host, float x, float y, float radius, std::uint32_t color, float thickness) {
    if (!Painter(host)) return;
    if (thickness > 0.0f) ImGui::GetWindowDrawList()->AddCircle({x, y}, radius, color, 0, thickness);
    else ImGui::GetWindowDrawList()->AddCircleFilled({x, y}, radius, color);
}

void DrawText(const HkHost* host, float x, float y, float wrapWidth, std::uint32_t color, const char* text) {
    if (!Painter(host) || !text) return;
    ImGui::GetWindowDrawList()->AddText(nullptr, 0.0f, {x, y}, color, text, nullptr, std::max(wrapWidth, 0.0f));
    if (!host->owner->watchText) return;
    const auto size = ImGui::CalcTextSize(text, nullptr, false, wrapWidth > 0.0f ? wrapWidth : -1.0f);
    const auto low = ImGui::GetWindowDrawList()->GetClipRectMin(), high = ImGui::GetWindowDrawList()->GetClipRectMax();
    host->owner->watchText(text, {x, y, size.x, size.y}, {low.x, low.y, high.x - low.x, high.y - low.y});
}

void TextSize(const HkHost* host, const char* text, float wrapWidth, float* w, float* h) {
    const auto size = Painter(host) && text ? ImGui::CalcTextSize(text, nullptr, false, wrapWidth > 0.0f ? wrapWidth : -1.0f) : ImVec2{};
    if (w) *w = size.x;
    if (h) *h = size.y;
}

std::int32_t Button(const HkHost* host, const char* id, HkRect rect, const char* label, std::uint32_t flags) {
    if (!Painter(host) || !id || !label || rect.w < 1.0f || rect.h < 1.0f) return 0;
    ImGui::SetCursorScreenPos(From(rect));
    ImGui::PushID(id);
    ImGui::BeginDisabled(flags & HK_BUTTON_DISABLED);
    const bool clicked = Of(host).Button(label, rect.w, rect.h, flags & HK_BUTTON_PRIMARY);
    if (host->owner->watchText) {
        const auto size = ImGui::CalcTextSize(label);
        host->owner->watchText(label, {rect.x, rect.y, size.x, size.y}, rect);
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return clicked;
}

std::uint32_t Area(const HkHost* host, const char* id, HkRect rect) {
    if (!Painter(host) || !id || rect.w < 1.0f || rect.h < 1.0f) return 0;
    ImGui::SetCursorScreenPos(From(rect));
    ImGui::SetNextItemAllowOverlap(); // whatever is put on top later gets the pointer first
    const bool clicked = ImGui::InvisibleButton(id, {rect.w, rect.h});
    return (ImGui::IsItemHovered() ? HK_AREA_HOVERED : 0u) | (ImGui::IsItemActive() ? HK_AREA_HELD : 0u) |
           (clicked ? HK_AREA_CLICKED : 0u);
}

void Tooltip(const HkHost* host, const char* text) {
    if (!Painter(host) || !text || !*text || !HarkenSearch::TooltipItemHoverDwelled()) return;
    if (!ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 22.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void ClipPush(const HkHost* host, HkRect rect) {
    auto* plugin = Painter(host);
    if (!plugin) return;
    ImGui::PushClipRect(From(rect), To(rect), true);
    ++plugin->clips;
}

void ClipPop(const HkHost* host) {
    auto* plugin = Painter(host);
    if (!plugin || plugin->clips == 0) return;
    ImGui::PopClipRect();
    --plugin->clips;
}

std::uint64_t ImageUpdate(const HkHost* host, std::uint64_t image, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba) {
    return Caller(host) && rgba && w > 0 && h > 0 && w <= 8192 && h <= 8192 ? Of(host).Image(image, w, h, rgba) : 0;
}

void ImageFree(const HkHost* host, std::uint64_t image) {
    if (Caller(host) && image) Of(host).FreeImage(image);
}

void ImageDraw(const HkHost* host, std::uint64_t image, HkRect target, HkRect source) {
    if (Painter(host) && image)
        ImGui::GetWindowDrawList()->AddImage(static_cast<ImTextureID>(image), From(target), To(target), From(source), To(source));
}

constexpr HkCanvas kCanvas{sizeof(HkCanvas), FillRects, Outline, Line, Circle, DrawText, TextSize, Button, Area,
                           Tooltip, ClipPush, ClipPop, ImageUpdate, ImageFree, ImageDraw};

/* input */

void Pointer(const HkHost* host, HkPointer* out) {
    if (!out || out->size < sizeof(HkPointer)) return;
    const auto size = out->size;
    *out = {};
    out->size = size;
    const auto* plugin = Caller(host);
    if (!plugin || !host->owner->InFrame()) return;
    const auto& io = ImGui::GetIO();
    out->x = io.MousePos.x;
    out->y = io.MousePos.y;
    if (plugin->drawing && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        out->wheel = io.MouseWheel;
    const auto bits = [](const bool (&buttons)[5]) {
        return (buttons[ImGuiMouseButton_Left] ? HK_MOUSE_LEFT : 0u) | (buttons[ImGuiMouseButton_Right] ? HK_MOUSE_RIGHT : 0u);
    };
    out->down = bits(io.MouseDown);
    out->pressed = bits(io.MouseClicked);
    out->released = bits(io.MouseReleased);
    out->keys = (io.KeyShift ? HK_KEY_SHIFT : 0u) | (io.KeyCtrl ? HK_KEY_CTRL : 0u) | (io.KeyAlt ? HK_KEY_ALT : 0u);
}

void UseWheel(const HkHost* host) {
    if (Painter(host)) ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetID("##plugin-wheel"));
}

std::int32_t EscapePressed(const HkHost* host) {
    return Caller(host) && host->owner->InFrame() && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
}

std::int32_t IsDrag(const HkHost* host, float dx, float dy) { return Caller(host) && HasWaveformExportDragDistance(dx, dy); }

constexpr HkInput kInput{sizeof(HkInput), Pointer, UseWheel, EscapePressed, IsDrag};

/* menu */

void MenuOpen(const HkHost* host, const char* id) {
    const auto* plugin = Painter(host);
    if (!plugin || !id) return;
    const Names names(*plugin);
    ImGui::OpenPopup(id);
}

std::int32_t MenuItems(const HkMenuItem* items, std::uint32_t count, std::int32_t parent,
                       const std::unordered_set<std::int32_t>& parents, int depth = 0) {
    std::int32_t chosen = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& item = items[index];
        if (item.parent != parent) continue;
        if (item.flags & HK_ITEM_SEPARATOR) {
            ImGui::Separator();
            continue;
        }
        const char* label = item.label ? item.label : "";
        const bool enabled = !(item.flags & HK_ITEM_DISABLED);
        ImGui::PushID(item.id);
        if (depth < 3 && parents.count(item.id)) {
            if (ImGui::BeginMenu(label, enabled)) {
                if (const auto inner = MenuItems(items, count, item.id, parents, depth + 1)) chosen = inner;
                ImGui::EndMenu();
            }
        } else if (ImGui::MenuItem(label, nullptr, item.flags & HK_ITEM_CHECKED, enabled)) {
            chosen = item.id;
        }
        ImGui::PopID();
    }
    return chosen;
}

std::int32_t Menu(const HkHost* host, const char* id, const HkMenuItem* items, std::uint32_t count) {
    const auto* plugin = Painter(host);
    if (!plugin || !id || !items) return 0;
    const Names names(*plugin);
    if (!ImGui::BeginPopup(id)) return 0;
    std::unordered_set<std::int32_t> parents;
    for (std::uint32_t index = 0; index < count; ++index) parents.insert(items[index].parent);
    const auto chosen = MenuItems(items, count, 0, parents);
    ImGui::EndPopup();
    return chosen;
}

std::int32_t Confirm(const HkHost* host, const char* id, const char* title, const char* text,
                     const char* const* buttons, std::uint32_t count) {
    auto* plugin = Caller(host);
    if (!plugin || !host->owner->InFrame() || !id || !title || !buttons || count == 0 || count > 4) return 0;
    const Names names(*plugin);
    const auto answer = Of(host).Ask(id, title, text ? text : "", {buttons, buttons + count});
    plugin->asking = true;
    plugin->answered = plugin->answered || answer > 0;
    return answer;
}

constexpr HkMenu kMenu{sizeof(HkMenu), MenuOpen, Menu, Confirm};

/* drag */

DragCard CardFrom(const HkDragCard* card) {
    if (!card || card->size < sizeof(HkDragCard)) return {};
    const auto count = card->peaks ? std::min<std::uint32_t>(card->peak_count, 100000) : 0;
    return {card->title ? card->title : "", card->source, {card->peaks, card->peaks + count}};
}

std::int32_t DragFiles(const HkHost* host, const char* const* paths, std::uint32_t count, std::uint32_t targets, const HkDragCard* card) {
    const auto* plugin = Caller(host);
    if (!plugin || !host->owner->InFrame() || !plugin->manifest.Uses("export") || !paths || count == 0 || count > 1000) return 0;
    return Of(host).DragFiles(plugin->id, {paths, paths + count}, targets, CardFrom(card));
}

void DragInside(const HkHost* host, std::uint32_t targets, const HkDragCard* card) {
    if (const auto* plugin = Caller(host); plugin && host->owner->InFrame()) Of(host).DragInside(plugin->id, targets, CardFrom(card));
}

constexpr HkDrag kDrag{sizeof(HkDrag), DragFiles, DragInside};

/* spectrogram */

void* SpectrogramCreate(std::uint32_t rate, float seconds, HkSpectrogramShape* shape) {
    if (!shape || shape->size < sizeof(HkSpectrogramShape) || rate == 0 || !(seconds > 0.0f)) return nullptr;
    const int window = ComputeReadableSpectrogramAnalysisFftSize(GetReadableSpectrogramPreset().fftSize, seconds);
    const int height = ComputeReadableSpectrogramTextureHeight(window / 2);
    shape->height = static_cast<std::uint32_t>(height);
    shape->window = static_cast<std::uint32_t>(window);
    try {
        return new SpectrogramColumnRenderer(window, rate, seconds, height);
    } catch (...) {
        return nullptr;
    }
}

void SpectrogramColumn(void* spectrogram, const float* mono, std::uint64_t count, std::int64_t center, std::uint8_t* rgba, std::uint32_t stride) {
    if (spectrogram && mono && rgba && stride >= 4)
        static_cast<SpectrogramColumnRenderer*>(spectrogram)->Render(mono, static_cast<std::size_t>(count), center, rgba, stride);
}

void SpectrogramDestroy(void* spectrogram) { delete static_cast<SpectrogramColumnRenderer*>(spectrogram); }

float SpectrogramShare(const HkHost* host) { return Caller(host) ? Of(host).SpectrogramShare() : 0.5f; }

constexpr HkSpectrogram kSpectrogram{sizeof(HkSpectrogram), SpectrogramCreate, SpectrogramColumn, SpectrogramDestroy, SpectrogramShare};

/* settings */

std::int32_t SettingGet(const HkHost* host, const char* key, char* out, std::uint32_t cap) {
    const auto* plugin = Caller(host);
    if (!plugin || !key) return -1;
    const auto& settings = plugin->manifest.settings;
    const bool declared = std::any_of(settings.begin(), settings.end(), [&](const SettingField& field) { return field.key == key; });
    if (!declared && !Of(host).Values().count("plugin." + plugin->id + "." + key)) {
        Copy({}, out, cap);
        return -1;
    }
    return Copy(host->owner->Value(*plugin, key), out, cap);
}

void SettingSet(const HkHost* host, const char* key, const char* value) {
    if (auto* plugin = Caller(host); plugin && key && *key && value) host->owner->SetValue(*plugin, key, value);
}

void SettingsOpen(const HkHost* host) {
    if (const auto* plugin = Caller(host)) Of(host).OpenSettings(plugin->id);
}

constexpr HkSettings kSettings{sizeof(HkSettings), SettingGet, SettingSet, SettingsOpen};

/* files */

std::int32_t Given(const HkHost* host, const char* ability, const std::function<std::string()>& answer, char* out, std::uint32_t cap) {
    const auto* plugin = Caller(host);
    return Copy(plugin && (!ability || plugin->manifest.Uses(ability)) ? answer() : std::string{}, out, cap);
}

std::int32_t DataFolder(const HkHost* host, char* out, std::uint32_t cap) {
    return Given(host, nullptr, [&] {
        const auto folder = Of(host).DataFolder(host->plugin->id);
        return Platform::FileSystem::EnsureDirectoryExists(folder) ? folder : std::string{};
    }, out, cap);
}

std::int32_t ExportFolder(const HkHost* host, char* out, std::uint32_t cap) {
    return Given(host, "export", [&] {
        const auto& settings = host->plugin->manifest.settings;
        const auto field = std::find_if(settings.begin(), settings.end(),
            [](const SettingField& item) { return item.kind == SettingKind::Folder && item.fallback != kNextToLibrary; });
        return field == settings.end() ? Of(host).DefaultExportFolder(host->plugin->manifest.name.en) : host->owner->Value(*host->plugin, field->key);
    }, out, cap);
}

std::int32_t AskSave(const HkHost* host, const char* suggested, char* out, std::uint32_t cap) {
    return Given(host, "export", [&] { return Of(host).AskSave(suggested ? suggested : ""); }, out, cap);
}

std::int32_t AskFolder(const HkHost* host, char* out, std::uint32_t cap) {
    return Given(host, "export", [&] { return Of(host).AskFolder(); }, out, cap);
}

constexpr HkFiles kFiles{sizeof(HkFiles), DataFolder, ExportFolder, AskSave, AskFolder};

/* library */

std::int32_t Library(const HkHost* host, char* out, std::uint32_t cap) {
    return Given(host, nullptr, [&] { return Of(host).Library(); }, out, cap);
}

std::int32_t AddFiles(const HkHost* host, const char* library, const char* const* paths, std::uint32_t count, std::int64_t playlist) {
    if (!Caller(host) || !library || !paths || count == 0 || count > 10000) return 0;
    return Of(host).AddFiles(library, {paths, paths + count}, playlist);
}

std::int32_t PlaylistAt(const HkHost* host, std::uint32_t index, std::int64_t* id, char* name, std::uint32_t cap) {
    std::int64_t playlist = 0;
    std::string text;
    if (!Caller(host) || !Of(host).PlaylistAt(index, playlist, text)) return 0;
    if (id) *id = playlist;
    Copy(text, name, cap);
    return 1;
}

constexpr HkLibrary kLibrary{sizeof(HkLibrary), Library, AddFiles, PlaylistAt};

/* player */

void Load(const HkHost* host, const char* path, std::int32_t play) {
    if (Caller(host) && path && *path) Of(host).Play(path, play != 0);
}

std::int32_t Loaded(const HkHost* host, char* out, std::uint32_t cap) {
    return Given(host, nullptr, [&] { return Of(host).Loaded(); }, out, cap);
}

std::int32_t OutputName(const HkHost* host, char* out, std::uint32_t cap) {
    return Given(host, nullptr, [&] { return Of(host).OutputName(); }, out, cap);
}

float WaveformScale(const HkHost* host) { return Caller(host) ? Of(host).WaveformScale() : 1.0f; }

constexpr HkPlayer kPlayer{sizeof(HkPlayer), Load, Loaded, OutputName, WaveformScale};

}

const void* Capability(const Plugin& plugin, std::string_view name) {
    if (name == "harken.look/1") return &kLook;
    if (name == "harken.canvas/1") return &kCanvas;
    if (name == "harken.input/1") return &kInput;
    if (name == "harken.menu/1") return &kMenu;
    if (name == "harken.settings/1") return &kSettings;
    if (name == "harken.drag/1") return &kDrag;
    if (name == "harken.spectrogram/1") return &kSpectrogram;
    if (name == "harken.files/1") return &kFiles;
    if (name == "harken.library/1") return plugin.manifest.Uses("library") ? &kLibrary : nullptr;
    if (name == "harken.player/1") return plugin.manifest.Uses("player") ? &kPlayer : nullptr;
    return nullptr;
}

}
