#pragma once

namespace Platform::MacViewports {
void InstallViewportCallbacks();
void UpdateScreens();
bool HasVisibleWindow();
void TraceShutdown();
}
