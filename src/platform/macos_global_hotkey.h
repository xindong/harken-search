#pragma once

#include "imgui.h"

namespace Platform::MacHotkey {
// Main thread only. Replacing a binding always releases the previous one.
bool Register(ImGuiKey key, bool ctrl, bool shift, bool alt, void (*toggle)());
void Reset();
}
