#include "Panel.h"

#include <cstring>

using harken::loopback::Endpoint;
using harken::loopback::Harken;
using harken::loopback::Panel;

struct HkPlugin {
    Panel panel;
};

namespace {

void Copy(const std::string& text, char* out, uint32_t cap) {
    if (!cap) return;
    const auto size = std::min<size_t>(text.size(), cap - 1);
    std::memcpy(out, text.data(), size);
    out[size] = 0;
}

HkPlugin* Create(const HkHostApi* api) {
    const Harken harken(*api);
    return harken.Complete() ? new HkPlugin{Panel(harken)} : nullptr;
}

void Destroy(HkPlugin* self) { delete self; }
void Draw(HkPlugin* self, const HkPanelFrame* frame) { self->panel.Draw(*frame); }
void Tick(HkPlugin* self) { self->panel.Tick(); }
int32_t Stop(HkPlugin* self, int32_t) { return self->panel.Stop(); }
void SettingChanged(HkPlugin* self, const char* key, const char* value) { self->panel.SettingChanged(key, value); }

int32_t SettingOption(HkPlugin* self, const char*, uint32_t index, char* value, uint32_t valueCap, char* label, uint32_t labelCap) {
    Endpoint choice;
    if (!self->panel.Source(index, choice)) return 0;
    Copy(choice.id, value, valueCap);
    Copy(choice.name, label, labelCap);
    return 1;
}

int32_t SettingText(HkPlugin* self, const char* key, char* out, uint32_t cap) {
    const auto text = self->panel.Info(key);
    Copy(text, out, cap);
    return static_cast<int32_t>(text.size());
}

void Dropped(HkPlugin* self, int32_t target, int64_t id) { self->panel.Dropped(target, id); }
void PanelClosed(HkPlugin* self) { self->panel.Closed(); }

constexpr HkPluginApi kApi{sizeof(HkPluginApi), Create, Destroy, Draw, Tick, Stop, SettingChanged, SettingOption, SettingText, Dropped, PanelClosed};

}

const HkPluginApi* harken_plugin_entry(uint32_t major, uint32_t) {
    return major == HARKEN_PLUGIN_API_MAJOR ? &kApi : nullptr;
}
