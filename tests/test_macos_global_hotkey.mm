#include "platform/macos_global_hotkey.h"
#include "ShowManagerHotkeyInput.h"

#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#include <cstdio>

namespace {
bool CheckRecording(bool mac, ImGuiKey modifier, bool expectedCapture) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigMacOSXBehaviors = mac;
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640, 480);
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    io.AddKeyEvent(modifier, true);
    io.AddKeyEvent(ImGuiMod_Alt, true);
    io.AddKeyEvent(ImGuiKey_J, true);
    ImGui::NewFrame();
    bool ctrl = false, shift = true, alt = false;
    bool captured = harken::settings::CaptureShowManagerModifiers(io, ctrl, shift, alt);
    bool ok = ImGui::IsKeyPressed(ImGuiKey_J) && captured == expectedCapture &&
              ctrl == expectedCapture && shift != expectedCapture && alt == expectedCapture;
    ImGui::EndFrame();
    ImGui::DestroyContext();
    return ok;
}

int toggles = 0;
void Toggle() { ++toggles; }

// Deliver a Carbon notification only to this test process.
OSStatus Notify(UInt32 kind, UInt32 generation) {
    EventRef event = nullptr;
    OSStatus status = CreateEvent(nullptr, kEventClassKeyboard, kind, 0, 0, &event);
    if (status != noErr) return status;
    EventHotKeyID id{0x484B5348, generation};
    status = SetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, sizeof(id), &id);
    if (status == noErr) status = SendEventToEventTarget(event, GetApplicationEventTarget());
    ReleaseEvent(event);
    return status;
}
bool Available(UInt32 key) {
    EventHotKeyRef ref = nullptr;
    if (RegisterEventHotKey(key, controlKey | shiftKey | optionKey, {0x54455354, 1},
                            GetApplicationEventTarget(), kEventHotKeyExclusive, &ref) != noErr)
        return false;
    return UnregisterEventHotKey(ref) == noErr;
}
}

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "FAIL %s\\n", #expr); return 1; } } while (0)

int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        CHECK(CheckRecording(true, ImGuiMod_Ctrl, true));
        CHECK(CheckRecording(true, ImGuiMod_Super, false));
        CHECK(CheckRecording(false, ImGuiMod_Ctrl, true));
        using namespace Platform::MacHotkey;
        CHECK(Register(ImGuiKey_A, true, true, true, Toggle)); // virtual code zero
        CHECK(!Available(kVK_ANSI_A));
        CHECK(Notify(kEventHotKeyPressed, 1) == noErr && toggles == 1);
        CHECK(Notify(kEventHotKeyPressed, 1) == noErr && toggles == 1);
        CHECK(Notify(kEventHotKeyReleased, 1) == noErr);
        CHECK(Notify(kEventHotKeyPressed, 1) == noErr && toggles == 2);
        CHECK(Register(ImGuiKey_F17, true, true, true, Toggle));
        CHECK(Available(kVK_ANSI_A) && !Available(kVK_F17));
        Notify(kEventHotKeyPressed, 1);
        CHECK(toggles == 2);
        CHECK(Notify(kEventHotKeyPressed, 2) == noErr && toggles == 3);
        CHECK(Register(ImGuiKey_None, false, false, false, Toggle));
        CHECK(Available(kVK_F17));
        CHECK(!Register(ImGuiKey_MouseLeft, true, true, true, Toggle));
        EventHotKeyRef occupied = nullptr;
        CHECK(RegisterEventHotKey(kVK_F17, controlKey | shiftKey | optionKey, {0x54455354, 2},
              GetApplicationEventTarget(), kEventHotKeyExclusive, &occupied) == noErr);
        CHECK(!Register(ImGuiKey_F17, true, true, true, Toggle));
        CHECK(UnregisterEventHotKey(occupied) == noErr);
        CHECK(Register(ImGuiKey_F17, true, true, true, Toggle));
        Reset();
        CHECK(Available(kVK_F17));
        std::puts("PASS recording, mapping, repeat, rebind, stale event, clear, conflict, retry, teardown");
    }
}
