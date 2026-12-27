// A real dylib, loaded only in the auxiliary process.
#include "../../sdk/include/harken_plugin.h"
#include <string>
#include <unistd.h>

struct HkPlugin { const HkHostApi* api; };

const HkPluginApi* harken_plugin_entry(uint32_t, uint32_t) {
    static const HkPluginApi calls{
        sizeof(HkPluginApi),
        [](const HkHostApi* host) -> HkPlugin* {
            if (host->get_capability(host->host, "harken.library/1")) return nullptr;
            return new HkPlugin{host};
        },
        [](HkPlugin* p) { delete p; },
        nullptr,
        [](HkPlugin*) { _exit(73); }, // failure must not reach the parent or the other worker
        [](HkPlugin*, int reason) -> int { return reason == HK_STOP_EXIT ? HK_STOP_WAIT : HK_STOPPED; },
        nullptr, nullptr, nullptr,
        [](HkPlugin* p, int target, int64_t id) {
            auto text = std::to_string(target) + "/" + std::to_string(id);
            p->api->log(p->api->host, HK_LOG_INFO, text.c_str());
        }
    };
    return &calls;
}
