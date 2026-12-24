// A small working plugin to start from: a line of text, a button, one setting, and a number
// that is still there after a restart. Everything a plugin can do is in harken_plugin.h.
#include <harken_plugin.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

struct HkPlugin {
    const HkHost* host;
    const HkLook* look;
    const HkCanvas* canvas;
    const HkSettings* settings;
    int count = 0;
    int step = 1;
};

namespace {

template <class Ability>
const Ability* Find(const HkHostApi* api, const char* name) {
    return static_cast<const Ability*>(api->get_capability(api->host, name));
}

int Number(const HkPlugin& self, const char* key) {
    char text[32]{};
    self.settings->get(self.host, key, text, sizeof(text));
    return std::atoi(text);
}

HkPlugin* Create(const HkHostApi* api) {
    auto* self = new HkPlugin{api->host, Find<HkLook>(api, "harken.look/1"), Find<HkCanvas>(api, "harken.canvas/1"),
                              Find<HkSettings>(api, "harken.settings/1")};
    self->count = Number(*self, "count");
    self->step = Number(*self, "step");
    return self;
}

void Destroy(HkPlugin* self) { delete self; }

void Draw(HkPlugin* self, const HkPanelFrame* frame) {
    const float gap = 12 * frame->scale; // between things; Harken keeps the frame around the area
    const float line = self->look->line_height(self->host);
    const HkRect area = frame->area;

    char number[32];
    std::snprintf(number, sizeof(number), "%d", self->count);
    const char* label = self->look->text(self->host, "count");
    float labelWidth = 0, height = 0;
    self->canvas->text_size(self->host, label, 0, &labelWidth, &height);
    const float y = area.y;
    const auto muted = self->look->color(self->host, HK_COLOR_TEXT_MUTED, 1);
    const auto ink = self->look->color(self->host, HK_COLOR_TEXT, 1);
    self->canvas->text(self->host, area.x, y, 0, muted, label);
    self->canvas->text(self->host, area.x + labelWidth + gap, y, 0, ink, number);

    const char* add = self->look->text(self->host, "add");
    float width = 0;
    self->canvas->text_size(self->host, add, 0, &width, nullptr);
    const HkRect button{area.x, y + height + gap, width + 4 * gap, line};
    if (self->canvas->button(self->host, "add", button, add, HK_BUTTON_PRIMARY)) {
        self->count += self->step;
        std::snprintf(number, sizeof(number), "%d", self->count);
        self->settings->set(self->host, "count", number);
    }
}

void SettingChanged(HkPlugin* self, const char* key, const char* value) {
    if (!std::strcmp(key, "step")) self->step = std::atoi(value);
}

constexpr HkPluginApi kApi{
    sizeof(HkPluginApi), Create, Destroy, Draw,
    nullptr, // tick: called every frame, also while the panel is hidden
    nullptr, // stop: asked before the plugin goes away, the place to mention unsaved work
    SettingChanged,
    nullptr, // setting_option: choices that are only known while running
    nullptr, // setting_text: a line of information in Settings
    nullptr, // dropped: where something the user dragged out of the panel ended up
    nullptr, // panel_closed: the user closed the panel
};

}

const HkPluginApi* harken_plugin_entry(uint32_t major, uint32_t) {
    return major == HARKEN_PLUGIN_API_MAJOR ? &kApi : nullptr;
}
