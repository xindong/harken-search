#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include "WindowsMain.h"
#include "UiHostServices.h"
#include "platform/shim_window.h"

#include <cstdio>

@interface CoordinateTestScreen : NSObject
@property NSRect frame;
@end

@implementation CoordinateTestScreen
@end

@interface CoordinateTestWindow : NSObject
@property NSRect frame;
@property (assign) CoordinateTestScreen* screen;
@end

@implementation CoordinateTestWindow
- (BOOL)isKeyWindow { return YES; }
- (BOOL)isMiniaturized { return NO; }
- (BOOL)isZoomed { return NO; }
- (void)setFrame:(NSRect)frame display:(BOOL)display {
    (void)display;
    self.frame = frame;
}
- (NSRect)contentRectForFrameRect:(NSRect)frame {
    frame.size.height -= 24;
    return frame;
}
@end

namespace {

class ScopedScreens {
public:
    explicit ScopedScreens(NSArray* screens)
        : method_(class_getClassMethod([NSScreen class], @selector(screens))),
          replacement_(imp_implementationWithBlock(^NSArray*(id) { return screens; })),
          original_(method_setImplementation(method_, replacement_)) {}

    ~ScopedScreens() {
        method_setImplementation(method_, original_);
        imp_removeBlock(replacement_);
    }

private:
    Method method_;
    IMP replacement_;
    IMP original_;
};

bool Check(bool passed, const char* label) {
    std::printf("%s: %s\n", label, passed ? "PASS" : "FAIL");
    return passed;
}

bool CheckPosition(HarkenPlatformWindow* handle, WINDOWPLACEMENT* placement) {
    return GetWindowPlacement(handle, placement)
        && placement->rcNormalPosition.left == -160
        && placement->rcNormalPosition.top == -80
        && placement->rcNormalPosition.right == 240
        && placement->rcNormalPosition.bottom == 80;
}

bool CheckClientPoint(HarkenPlatformWindow* handle) {
    POINT point{12, 10};
    return ClientToScreen(handle, &point) && point.x == -148 && point.y == -46;
}

}

int main() {
    @autoreleasepool {
        bool passed = Check(g_hwnd == nullptr && HarkenSearch::UiHost::MainWindowOwner() == nullptr,
                            "no owner before registering a window");
        CoordinateTestScreen* primary = [CoordinateTestScreen new];
        primary.frame = NSMakeRect(0, 0, 1920, 1080);
        CoordinateTestScreen* secondary = [CoordinateTestScreen new];
        secondary.frame = NSMakeRect(-1280, 1080, 1280, 900);
        const ScopedScreens screens(@[primary, secondary]);
        CoordinateTestWindow* window = [CoordinateTestWindow new];
        window.screen = primary;
        const NSRect savedFrame = NSMakeRect(-160, 1000, 400, 160);
        window.frame = savedFrame;
        Platform::Shim::RegisterMainWindow((__bridge void*)window);
        HarkenPlatformWindow* handle = GetForegroundWindow();

        WINDOWPLACEMENT savedPlacement{};
        WINDOWPLACEMENT secondaryPlacement{};
        passed &= Check(handle && g_hwnd == handle
                            && HarkenSearch::UiHost::MainWindowOwner() == (__bridge void*)window,
                        "shared UI handle and native owner refer to the registered window");
        passed &= Check(CheckPosition(handle, &savedPlacement), "primary placement");
        passed &= Check(CheckClientPoint(handle), "primary client point");
        window.screen = secondary;
        passed &= Check(CheckPosition(handle, &secondaryPlacement), "fixed placement on secondary");
        passed &= Check(CheckClientPoint(handle), "fixed client point on secondary");
        window.frame = NSMakeRect(-600, 1300, 440, 210);
        passed &= Check(SetWindowPlacement(handle, &savedPlacement)
                            && NSEqualRects(window.frame, savedFrame),
                        "restore primary placement from secondary");
        window.screen = nil;
        passed &= Check(CheckPosition(handle, &secondaryPlacement) && CheckClientPoint(handle),
                        "desktop coordinates for a window without a screen");
        {
            const ScopedScreens noScreens(@[]);
            POINT point{12, 10};
            WINDOWPLACEMENT placement{};
            passed &= Check(!ClientToScreen(handle, &point) && point.x == 12 && point.y == 10
                                && !GetWindowPlacement(handle, &placement)
                                && !SetWindowPlacement(handle, &savedPlacement)
                                && NSEqualRects(window.frame, savedFrame),
                            "report unavailable desktop without changing coordinates");
        }
        Platform::Shim::RegisterMainWindow(nullptr);
        passed &= Check(g_hwnd == nullptr && GetForegroundWindow() == nullptr
                            && HarkenSearch::UiHost::MainWindowOwner() == nullptr,
                        "unregister clears all window accessors");
        return passed ? 0 : 1;
    }
}
