// Exercise real AppKit windows and GL resource ownership on a logged-in Mac.
#import <Cocoa/Cocoa.h>
#include "imgui.h"
#include "imgui_impl_osx.h"
#include "platform/macos_viewports.h"
#include "platform/floating_window_corners.h"
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSOpenGLPixelFormatAttribute format[] = {NSOpenGLPFADoubleBuffer, 0};
        auto* pixel = [[NSOpenGLPixelFormat alloc] initWithAttributes:format];
        auto* owner = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 60, 480, 320)
            styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        owner.releasedWhenClosed = NO;
        auto* mainView = [[NSOpenGLView alloc] initWithFrame:owner.contentView.bounds pixelFormat:pixel];
        owner.contentView = mainView;
        [mainView.openGLContext makeCurrentContext];
        CHECK(mainView.openGLContext != nil);
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
        CHECK(ImGui_ImplOSX_Init(mainView));
        Platform::MacViewports::InstallViewportCallbacks();
        auto& platform = ImGui::GetPlatformIO();
        CHECK(!platform.Monitors.empty());
        CHECK(!Platform::ApplyNativeFloatingWindowCorners((void*)owner, 8));
        auto* live = [NSHashTable weakObjectsHashTable];
        for (int i = 0; i < 12; ++i) {
            @autoreleasepool {
                ImGuiViewport panel;
                panel.ID = i + 1;
                panel.Size = ImVec2(180, 240);
                panel.Pos = ImVec2(100 + i, 160);
                platform.Platform_CreateWindow(&panel);
                NSWindow* window = (NSWindow*)panel.PlatformHandle;
                auto* view = (NSOpenGLView*)window.contentView;
                CHECK(window && window != owner && view.openGLContext);
                [live addObject:window];
                [live addObject:view];
                [live addObject:view.openGLContext];
                CHECK(CGLGetShareGroup(view.openGLContext.CGLContextObj) ==
                      CGLGetShareGroup(mainView.openGLContext.CGLContextObj));
                platform.Platform_ShowWindow(&panel);
                CHECK(window.parentWindow == owner);
                CHECK(Platform::ApplyNativeFloatingWindowCorners(panel.PlatformHandle, 8));
                panel.Pos = ImVec2(240, 220 + i);
                platform.Platform_SetWindowPos(&panel, panel.Pos);
                platform.Platform_SetWindowSize(&panel, ImVec2(200, 250));
                const auto pos = platform.Platform_GetWindowPos(&panel);
                const auto size = platform.Platform_GetWindowSize(&panel);
                CHECK(pos.x == panel.Pos.x && pos.y == panel.Pos.y);
                CHECK(size.x == 200 && size.y == 250);
                platform.Platform_RenderWindow(&panel, nullptr);
                CHECK(NSOpenGLContext.currentContext == view.openGLContext);
                platform.Platform_SwapBuffers(&panel, nullptr);
                [mainView.openGLContext makeCurrentContext];
                [window retain];
                platform.Platform_DestroyWindow(&panel);
                CHECK(!panel.PlatformHandle && !panel.PlatformHandleRaw);
                CHECK(!owner.childWindows.count && !window.visible);
                [window release];
            }
        }
        // AppKit finishes closing ordered windows on subsequent run-loop turns.
        for (int i = 0; i < 10; ++i) {
            @autoreleasepool {
                [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.03]];
            }
        }
        std::printf("12 cycles, remaining windows/views/contexts: %lu\n", (unsigned long)live.allObjects.count);
        for (id object in live.allObjects) NSLog(@"still live: %@", [object class]);
        CHECK(live.allObjects.count == 0);
        ImGui::DestroyPlatformWindows();
        ImGui_ImplOSX_Shutdown();
        ImGui::DestroyContext();
        [NSOpenGLContext clearCurrentContext];
        [owner close];
        [mainView release];
        [pixel release];
        [owner release];
    }
    return 0;
}
