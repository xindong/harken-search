// A plugin for the tests that behaves as badly as its setting "mode" says.
#include "../../sdk/include/harken_plugin.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

struct HkPlugin {
    const HkHostApi* host;
    std::string mode;
    int answer = 0;
    float from = 0;        // where a button went down
    bool carrying = false; // with the right one
};

namespace {

template <class T>
const T* Ability(const HkHostApi* host, const char* id) { return static_cast<const T*>(host->get_capability(host->host, id)); }

void Log(const HkHostApi* host, const std::string& text) { host->log(host->host, HK_LOG_INFO, text.c_str()); }

[[noreturn]] void Crash() {
    volatile int* nowhere = nullptr;
    *nowhere = 1;
    throw 0;
}

int Deeper(int depth) {
    volatile char space[16384];
    space[depth % sizeof(space)] = 1;
    return depth < 0 ? 0 : Deeper(depth + 1) + space[0];
}

std::string Mode(const HkHostApi* host) {
    char mode[64]{};
    Ability<HkSettings>(host, "harken.settings/1")->get(host->host, "mode", mode, sizeof(mode));
    return mode;
}

HkPlugin* Create(const HkHostApi* host) {
    const auto mode = Mode(host);
    if (mode == "create-crash") Crash();
    if (mode == "create-nothing") return nullptr;
    Log(host, "create " + mode);
    Log(host, Ability<HkLibrary>(host, "harken.library/1") ? "library yes" : "library no");
    Log(host, Ability<HkPlayer>(host, "harken.player/1") ? "player yes" : "player no");
    Log(host, host->get_capability(host->host, "harken.canvas/9") ? "canvas/9 yes" : "canvas/9 no");
    char folder[260]{};
    Ability<HkFiles>(host, "harken.files/1")->export_folder(host->host, folder, sizeof(folder));
    Log(host, std::string("export ") + folder);
    return new HkPlugin{host, mode};
}

void Destroy(HkPlugin* self) {
    if (self->mode == "destroy-crash") Crash();
    Log(self->host, "destroy");
    delete self;
}

void Drag(HkPlugin* self, uint32_t touched) {
    const auto* host = self->host->host;
    const auto* input = Ability<HkInput>(self->host, "harken.input/1");
    const auto* drag = Ability<HkDrag>(self->host, "harken.drag/1");
    const float peaks[]{0.2f, 0.9f, 0.4f};
    const HkDragCard card{sizeof(HkDragCard), "Probe", {}, peaks, 3};
    HkPointer pointer{sizeof(HkPointer)};
    input->pointer(host, &pointer);
    if (pointer.pressed) self->from = pointer.x;
    if ((touched & HK_AREA_HOVERED) && (pointer.pressed & HK_MOUSE_RIGHT)) self->carrying = true;
    if (!(pointer.down & HK_MOUSE_RIGHT)) self->carrying = false;
    if (!input->is_drag(host, pointer.x - self->from, 0)) return;
    if (self->carrying) drag->inside(host, HK_DROP_LIBRARY | HK_DROP_PLAYLIST | HK_DROP_PLAYER, &card);
    if (!(touched & HK_AREA_HELD)) return;
    char file[260]{};
    Ability<HkSettings>(self->host, "harken.settings/1")->get(host, "file", file, sizeof(file));
    const char* const files[]{file};
    Log(self->host, drag->files(host, files, 1, HK_DROP_LIBRARY | HK_DROP_PLAYLIST, &card) ? "files taken" : "files not taken");
}

void Draw(HkPlugin* self, const HkPanelFrame* frame) {
    const auto* host = self->host->host;
    const auto* canvas = Ability<HkCanvas>(self->host, "harken.canvas/1");
    const auto* look = Ability<HkLook>(self->host, "harken.look/1");
    canvas->clip_push(host, frame->area); // never popped: Harken has to cope
    const auto accent = look->color(host, HK_COLOR_ACCENT, 0.5f);
    const HkRect bars[]{{frame->area.x, frame->area.y, 10, 10}, {frame->area.x + 20, frame->area.y, 10, 20}};
    canvas->fill_rects(host, bars, 2, accent, 0);
    canvas->text(host, frame->area.x, frame->area.y, 0, accent, look->text(host, "hello"));
    if (frame->frame == 1) Log(self->host, look->text(host, "hello"));
    if (self->mode == "draw-crash") Crash();
    if (self->mode == "draw-throw") throw std::runtime_error("from the plugin");
    if (self->mode == "draw-overflow") Log(self->host, std::to_string(Deeper(1)));
    if (canvas->button(host, "go", {frame->area.x + 40, frame->area.y, 60, 24}, "Go", HK_BUTTON_PRIMARY)) Log(self->host, "clicked");
    if (self->mode == "drag") Drag(self, canvas->area(host, "drag", {frame->area.x, frame->area.y + 30, 200, 40}));
}

void Tick(HkPlugin* self) {
    if (self->mode == "tick-crash") Crash();
    if (self->mode == "thread-crash") std::thread(Crash).join();
    if (self->mode == "thread-call") {
        self->mode = "ok";
        std::thread([self] {
            Log(self->host, Ability<HkLook>(self->host, "harken.look/1")->color(self->host->host, HK_COLOR_TEXT, 1) ? "colour" : "no colour");
        }).join();
    }
}

int32_t Stop(HkPlugin* self, int32_t reason) {
    if (self->mode == "stop-crash") Crash();
    if (self->mode == "refuse") return HK_STOP_CANCELLED;
    if (self->mode == "wait") return HK_STOP_WAIT;
    if (self->mode == "ask") {
        static const char* const buttons[]{"Cancel", "Discard"};
        self->answer = Ability<HkMenu>(self->host, "harken.menu/1")->confirm(self->host->host, "unsaved", "Unsaved", "Discard it?", buttons, 2);
        return self->answer == 0 ? HK_STOP_WAIT : self->answer == 2 ? HK_STOPPED : HK_STOP_CANCELLED;
    }
    Log(self->host, "stop " + std::to_string(reason));
    return HK_STOPPED;
}

void SettingChanged(HkPlugin* self, const char* key, const char* value) {
    Log(self->host, std::string("setting ") + key + "=" + value);
    if (!std::strcmp(key, "mode")) self->mode = value;
}

int32_t SettingOption(HkPlugin*, const char*, uint32_t index, char* value, uint32_t valueCap, char* label, uint32_t labelCap) {
    if (index > 1) return 0;
    strcpy_s(value, valueCap, index ? "two" : "one");
    strcpy_s(label, labelCap, index ? "Two" : "One");
    return 1;
}

int32_t SettingText(HkPlugin* self, const char*, char* out, uint32_t cap) {
    strcpy_s(out, cap, self->mode.c_str());
    return static_cast<int32_t>(self->mode.size());
}

void Dropped(HkPlugin* self, int32_t target, int64_t id) { Log(self->host, "dropped " + std::to_string(target) + " " + std::to_string(id)); }

void PanelClosed(HkPlugin* self) { Log(self->host, "panel closed"); }

constexpr HkPluginApi kApi{sizeof(HkPluginApi), Create, Destroy, Draw, Tick, Stop, SettingChanged, SettingOption, SettingText, Dropped, PanelClosed};

}

const HkPluginApi* harken_plugin_entry(uint32_t major, uint32_t) { return major == HARKEN_PLUGIN_API_MAJOR ? &kApi : nullptr; }
