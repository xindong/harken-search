#include "backends/imgui_impl_osx.mm"

#include <cstdio>

namespace {

void ForwardEvent(NSEventType type, NSEventModifierFlags flags, unsigned short keyCode) {
    NSEvent* event = [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags
                                    timestamp:0 windowNumber:0 context:nil
                                   characters:@"o" charactersIgnoringModifiers:@"o"
                                    isARepeat:NO keyCode:keyCode];
    ImGui_ImplOSX_HandleEvent(event, nil);
}

bool Check(const char* name, bool sendModifierEvent, NSEventModifierFlags priorModifiers,
           NSEventModifierFlags keyModifiers, bool expectShift) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640, 480);
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    if (sendModifierEvent) ForwardEvent(NSEventTypeFlagsChanged, priorModifiers, kVK_Command);
    ForwardEvent(NSEventTypeKeyDown, keyModifiers, kVK_ANSI_O);
    bool pressed = false;
    for (int frame = 0; frame < 3 && !pressed; ++frame) {
        ImGui::NewFrame();
        pressed = ImGui::IsKeyPressed(ImGuiKey_O, false);
        ImGui::EndFrame();
    }
    const bool passed = pressed && io.KeyCtrl && io.KeyShift == expectShift &&
                        !io.KeyAlt && !io.KeySuper;
    std::printf("%s: Cmd=%d Shift=%d O=%d (%s)\n", name, io.KeyCtrl, io.KeyShift,
                pressed, passed ? "PASS" : "FAIL");
    ImGui::DestroyContext();
    return passed;
}

}

int main() {
    @autoreleasepool {
        const auto command = NSEventModifierFlagCommand;
        const auto folder = command | NSEventModifierFlagShift;
        bool passed = true;
        passed &= Check("Cmd+O with matching modifiers", true, command, command, false);
        passed &= Check("Cmd+Shift+O with matching modifiers", true, folder, folder, true);
        passed &= Check("Cmd+Shift+O without a modifier event", false, 0, folder, true);
        passed &= Check("Cmd+Shift+O after a Cmd-only modifier event", true, command, folder, true);
        passed &= Check("Cmd+O after a Cmd+Shift modifier event", true, folder, command, false);
        return passed ? 0 : 1;
    }
}
