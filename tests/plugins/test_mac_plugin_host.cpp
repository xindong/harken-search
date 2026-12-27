#include "platform/plugin_module.h"
#include "plugins/PluginHost.h"
#include <cstdio>
#include <string>

// This test pins a supplied fixture directly. Never resolve a user profile.
namespace Platform { std::string GetAppDataDir() { return {}; } }

namespace {
std::string last;
bool Launch(harken::plugins::Plugin& p, const char* path) {
    Platform::PluginModule::Module lib;
    p.api.host = &p.self;
    p.api.get_capability = [](const HkHost*, const char*) -> const void* { return nullptr; };
    p.api.log = [](const HkHost*, int, const char* text) { last = text; };
    if (!lib.Pin(path)) return false;
    lib.StartWorker(p);
    return p.Running();
}
}

int main(int argc, char** argv) {
    harken::plugins::Plugin a, b;
    if (argc != 2 || !Launch(a, argv[1]) || !Launch(b, argv[1])) return 1;
    uint32_t code = 0;
    if (Platform::PluginModule::Guarded([&] { a.calls.tick(a.instance); }, &code) || !code) return 2;
    a.worker.reset();
    for (int target : {HK_DROP_LIBRARY, HK_DROP_PLAYLIST, HK_DROP_PLAYER}) {
        b.calls.dropped(b.instance, target, 5000000001LL);
        if (last != std::to_string(target) + "/5000000001") return 3;
        std::puts(last.c_str());
    }
    if (b.calls.stop(b.instance, HK_STOP_EXIT) != HK_STOP_WAIT ||
        b.calls.stop(b.instance, HK_STOP_DISABLE) != HK_STOPPED) return 4;
    b.calls.destroy(b.instance);
    return 0;
}
