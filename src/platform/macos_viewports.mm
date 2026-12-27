// Cocoa platform callbacks for the shared ImGui workspace. The main window
// belongs to the application delegate. Each secondary viewport owns one window.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include "macos_viewports.h"
#include "floating_window_corners.h"
#include "imgui.h"
#include "imgui_impl_osx.h"
#include <cstdio>
#include <cstdlib>

namespace {
bool Probe() {
    static const bool enabled = std::getenv("HARKEN_VIEWPORT_PROBE") != nullptr;
    return enabled;
}
int created = 0, destroyed = 0, deallocated = 0;
NSWindow* Window(ImGuiViewport* vp) {
    return (__bridge NSWindow*)vp->PlatformHandle;
}
NSOpenGLView* View(ImGuiViewport* vp) {
    return (NSOpenGLView*)Window(vp).contentView;
}
NSPoint TopLeft(ImVec2 pos) {
    return NSMakePoint(pos.x, NSMaxY(NSScreen.screens.firstObject.frame) - pos.y);
}
ImVec2 Origin(NSRect frame) {
    return ImGui_ImplOSX_DesktopPoint(NSMinX(frame), NSMaxY(frame));
}
ImVec2 ViewportSize(NSRect frame) {
    return ImVec2((float)NSWidth(frame), (float)NSHeight(frame));
}
}

@interface HarkenViewportWindow : NSWindow <NSWindowDelegate>
@end

@implementation HarkenViewportWindow
- (BOOL)canBecomeKeyWindow { return !self.ignoresMouseEvents; }
- (BOOL)canBecomeMainWindow { return NO; }
- (void)windowDidMove:(NSNotification*)notification {
    // Moving the owner also moves AppKit child windows. Feed those changes
    // back before ImGui hit testing or the panel keeps its old mouse origin.
    if (auto* vp = ImGui::FindViewportByPlatformHandle((__bridge void*)self))
        vp->PlatformRequestMove = true;
}
- (void)performClose:(id)sender {
    if (auto* vp = ImGui::FindViewportByPlatformHandle((__bridge void*)self))
        vp->PlatformRequestClose = true;
}
- (void)dealloc {
    ++deallocated;
    if (Probe()) std::fprintf(stderr, "[viewport] dealloc total=%d\n", deallocated);
    [super dealloc];
}
@end

namespace Platform {
bool ApplyNativeFloatingWindowCorners(void* handle, int radius) {
    NSWindow* window = (__bridge NSWindow*)handle;
    if (![window isKindOfClass:[HarkenViewportWindow class]] || radius < 0) return false;
    NSView* content = window.contentView;
    if (!content.wantsLayer) content.wantsLayer = YES;
    if (content.layer.cornerRadius != radius) {
        content.layer.cornerRadius = radius;
        content.layer.masksToBounds = YES;
    }
    return true;
}

namespace MacViewports {
void UpdateScreens() {
    auto& monitors = ImGui::GetPlatformIO().Monitors;
    monitors.resize(0);
    for (NSScreen* screen in NSScreen.screens) {
        ImGuiPlatformMonitor m;
        m.MainPos = Origin(screen.frame);
        m.MainSize = ViewportSize(screen.frame);
        m.WorkPos = Origin(screen.visibleFrame);
        m.WorkSize = ViewportSize(screen.visibleFrame);
        // AppKit layout and input are in points. Pixel density is separate.
        m.DpiScale = 1.0f;
        m.PlatformHandle = (__bridge void*)screen;
        monitors.push_back(m);
    }
}

static void Create(ImGuiViewport* vp) {
    const NSPoint top = TopLeft(vp->Pos);
    const NSRect frame = NSMakeRect(top.x, top.y - vp->Size.y, vp->Size.x, vp->Size.y);
    HarkenViewportWindow* window = [[HarkenViewportWindow alloc]
        initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
        backing:NSBackingStoreBuffered defer:NO];
    window.releasedWhenClosed = NO;
    window.delegate = window;
    window.acceptsMouseMovedEvents = YES;
    window.opaque = NO;
    window.backgroundColor = NSColor.clearColor;
    window.colorSpace = NSColorSpace.sRGBColorSpace;
    window.hasShadow = YES;
    window.excludedFromWindowsMenu = YES;
    NSOpenGLView* main = View(ImGui::GetMainViewport());
    NSOpenGLView* view = [[[main class] alloc] initWithFrame:NSMakeRect(0, 0, vp->Size.x, vp->Size.y)
                                               pixelFormat:main.pixelFormat];
    NSOpenGLContext* context = [[NSOpenGLContext alloc] initWithFormat:main.pixelFormat
                                                        shareContext:main.openGLContext];
    [view setOpenGLContext:context];
    // Only the main drawable paces frames.
    const GLint interval = 0;
    [context setValues:&interval forParameter:NSOpenGLContextParameterSwapInterval];
    view.wantsBestResolutionOpenGLSurface = main.wantsBestResolutionOpenGLSurface;
    window.contentView = view;
    vp->PlatformHandle = vp->PlatformHandleRaw = (__bridge void*)window;
    ImGui_ImplOSX_AttachViewportInput(view);
    [view release];
    [context release];
    ++created;
    if (Probe()) std::fprintf(stderr, "[viewport] create id=%08x window=%ld size=%.0fx%.0f total=%d\n",
        vp->ID, (long)window.windowNumber, vp->Size.x, vp->Size.y, created);
}

static void Destroy(ImGuiViewport* vp) {
    if (vp == ImGui::GetMainViewport()) return;
    NSWindow* window = Window(vp);
    if (!window) return;
    window.delegate = nil;
    [window.parentWindow removeChildWindow:window];
    [window orderOut:nil];
    [window makeFirstResponder:nil];
    NSOpenGLView* view = View(vp);
    if (NSOpenGLContext.currentContext == view.openGLContext) [NSOpenGLContext clearCurrentContext];
    [view.openGLContext clearDrawable];
    [view clearGLContext];
    window.contentView = nil;
    [window close];
    [window release];
    vp->PlatformHandle = vp->PlatformHandleRaw = nullptr;
    ++destroyed;
    if (Probe()) std::fprintf(stderr, "[viewport] destroy id=%08x total=%d\n", vp->ID, destroyed);
}

bool HasVisibleWindow() {
    const auto& windows = ImGui::GetPlatformIO().Viewports;
    for (int i = 1; i < windows.Size; ++i) {
        NSWindow* window = Window(windows[i]);
        if (window.visible && !window.miniaturized &&
            (window.occlusionState & NSWindowOcclusionStateVisible)) return true;
    }
    return false;
}

void InstallViewportCallbacks() {
    UpdateScreens();
    auto& io = ImGui::GetPlatformIO();
    io.Platform_CreateWindow = Create;
    io.Platform_DestroyWindow = Destroy;
    io.Platform_ShowWindow = [](ImGuiViewport* vp) {
        // Keep a newly torn-off panel above its owner even while AppKit
        // delivers the remainder of the drag to the original key window.
        NSWindow* parent = Window(ImGui::GetMainViewport());
        if (vp->ParentViewport && Window(vp->ParentViewport))
            parent = Window(vp->ParentViewport);
        [parent addChildWindow:Window(vp) ordered:NSWindowAbove];
        if (!(vp->Flags & ImGuiViewportFlags_NoFocusOnAppearing) && !NSEvent.pressedMouseButtons)
            [Window(vp) makeKeyWindow];
    };
    io.Platform_GetWindowPos = [](ImGuiViewport* vp) {
        NSView* view = View(vp);
        return Origin([view.window convertRectToScreen:[view convertRect:view.bounds toView:nil]]);
    };
    io.Platform_SetWindowPos = [](ImGuiViewport* vp, ImVec2 pos) {
        [Window(vp) setFrameTopLeftPoint:TopLeft(pos)];
    };
    io.Platform_GetWindowSize = [](ImGuiViewport* vp) { return ViewportSize(View(vp).bounds); };
    io.Platform_SetWindowSize = [](ImGuiViewport* vp, ImVec2 size) {
        [Window(vp) setContentSize:NSMakeSize(size.x, size.y)];
        [Window(vp) setFrameTopLeftPoint:TopLeft(vp->Pos)];
    };
    io.Platform_GetWindowFramebufferScale = [](ImGuiViewport* vp) {
        const float scale = (float)Window(vp).backingScaleFactor;
        return ImVec2(scale, scale);
    };
    io.Platform_SetWindowFocus = [](ImGuiViewport* vp) { [Window(vp) makeKeyAndOrderFront:nil]; };
    io.Platform_GetWindowFocus = [](ImGuiViewport* vp) { return Window(vp).isKeyWindow == YES; };
    io.Platform_GetWindowMinimized = [](ImGuiViewport* vp) { return Window(vp).miniaturized == YES; };
    io.Platform_SetWindowTitle = [](ImGuiViewport* vp, const char* title) {
        Window(vp).title = [NSString stringWithUTF8String:title] ?: @"";
    };
    io.Platform_SetWindowAlpha = [](ImGuiViewport* vp, float alpha) { Window(vp).alphaValue = alpha; };
    io.Platform_UpdateWindow = [](ImGuiViewport* vp) {
        Window(vp).ignoresMouseEvents = (vp->Flags & ImGuiViewportFlags_NoInputs) != 0;
    };
    io.Platform_RenderWindow = [](ImGuiViewport* vp, void*) {
        NSOpenGLContext* context = View(vp).openGLContext;
        [context makeCurrentContext];
        [context update];
    };
    io.Platform_SwapBuffers = [](ImGuiViewport* vp, void*) { [View(vp).openGLContext flushBuffer]; };
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_PlatformHasViewports;
}

void TraceShutdown() {
    if (Probe()) std::fprintf(stderr, "[viewport] shutdown created=%d destroyed=%d deallocatedAtCallback=%d\n",
        created, destroyed, deallocated);
}
} // namespace MacViewports
} // namespace Platform
