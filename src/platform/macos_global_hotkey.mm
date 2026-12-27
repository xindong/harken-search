#include "platform/macos_global_hotkey.h"

#import <Carbon/Carbon.h>

// Use the same physical key map as the recorder in the bundled ImGui backend.
ImGuiKey ImGui_ImplOSX_KeyCodeToImGuiKey(int key_code);

namespace Platform::MacHotkey {
namespace {
constexpr OSType signature = 0x484B5348; // HKSH
EventHandlerRef handler = nullptr;
EventHotKeyRef registration = nullptr;
UInt32 generation = 0;
bool down = false;
void (*onPress)() = nullptr;

OSStatus HandleEvent(EventHandlerCallRef, EventRef event, void*) {
    EventHotKeyID id{};
    if (!registration || GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID,
            nullptr, sizeof(id), nullptr, &id) != noErr ||
        id.signature != signature || id.id != generation) {
        return eventNotHandledErr;
    }
    const bool pressed = GetEventKind(event) == kEventHotKeyPressed;
    const bool firstPress = pressed && !down;
    down = pressed;
    if (firstPress) onPress();
    return noErr;
}
} // namespace

void Reset() {
    if (registration) UnregisterEventHotKey(registration);
    if (handler) RemoveEventHandler(handler);
    registration = nullptr;
    handler = nullptr;
    onPress = nullptr;
    down = false;
}

bool Register(ImGuiKey key, bool ctrl, bool shift, bool alt, void (*toggle)()) {
    Reset();
    if (key == ImGuiKey_None) return true;
    if (!toggle || (key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper)) return false;

    UInt32 code = 0;
    while (code < 128 && ImGui_ImplOSX_KeyCodeToImGuiKey(code) != key) ++code;
    if (code == 128) return false;

    const EventTypeSpec types[] = {
        {kEventClassKeyboard, kEventHotKeyPressed},
        {kEventClassKeyboard, kEventHotKeyReleased},
    };
    auto target = GetApplicationEventTarget();
    if (InstallEventHandler(target, HandleEvent, 2, types, nullptr, &handler) != noErr)
        return false;
    const UInt32 mods = (ctrl ? controlKey : 0) | (shift ? shiftKey : 0) | (alt ? optionKey : 0);
    const EventHotKeyID id{signature, ++generation};
    if (RegisterEventHotKey(code, mods, id, target, kEventHotKeyExclusive, &registration) != noErr) {
        Reset();
        return false;
    }
    onPress = toggle;
    return true;
}
} // namespace Platform::MacHotkey
