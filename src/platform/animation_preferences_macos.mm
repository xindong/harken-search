#include "platform/animation_preferences.h"

#import <AppKit/AppKit.h>

namespace Platform::Animation {

bool ClientAreaAnimationEnabled() noexcept {
    return !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
}

}  // namespace Platform::Animation
