#pragma once

#include "imgui.h"

namespace harken::settings {
// Stored names are physical Ctrl/Alt. ImGui swaps Cmd and Ctrl on macOS.
// Ignore Cmd combinations without changing the binding or ending recording.
inline bool CaptureShowManagerModifiers(const ImGuiIO& io, bool& ctrl, bool& shift, bool& alt) {
    if (io.ConfigMacOSXBehaviors && io.KeyCtrl) return false;
    ctrl = io.ConfigMacOSXBehaviors ? io.KeySuper : io.KeyCtrl;
    shift = io.KeyShift;
    alt = io.KeyAlt;
    return true;
}
}
