#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>

#include "reaper_plugin.h"
#include "clippackage/ClipPackageFormat.h"
#include "ClipPackageImport.inl"

#include <algorithm>
#include <cstring>

namespace harken::reaper {
namespace {

constexpr int ArrangeViewId = 1000;
constexpr int ReaperPluginVersion = 0x20E;
using FindView = void* (*)(void*, int);
using SwellProvider = void* (*)(const char*);
using DragOperation = NSDragOperation (*)(id, SEL, id<NSDraggingInfo>);
using DragResult = BOOL (*)(id, SEL, id<NSDraggingInfo>);

FindView findView = nullptr;
NSView* hookedView = nil;
Class originalClass = Nil;
Class dropClass = Nil;
NSArray<NSPasteboardType>* originalTypes = nil;

NSString* TransferType()
{
    return [NSString stringWithUTF8String:ReaperDropPasteboardType];
}

fs::path TransferPath(id<NSDraggingInfo> drag)
{
    NSString* text = [drag.draggingPasteboard stringForType:TransferType()];
    if (!text.length) return {};
    NSURL* url = [NSURL URLWithString:text];
    if (!url.isFileURL || !url.path.fileSystemRepresentation) return {};
    const fs::path path(url.path.fileSystemRepresentation);
    return path.is_absolute() && path.extension() == ".harkenreaper" ? path : fs::path{};
}

bool HasTransfer(id<NSDraggingInfo> drag)
{
    return [drag.draggingPasteboard availableTypeFromArray:@[TransferType()]] != nil;
}

std::optional<double> DropTime(NSView* view, id<NSDraggingInfo> drag, ReaProject* project)
{
    const NSPoint point = [view convertPoint:drag.draggingLocation fromView:nil];
    const NSRect bounds = view.bounds;
    if (!project || !NSPointInRect(point, bounds)) return std::nullopt;
    double begin = 0, end = 0;
    api.GetSet_ArrangeView2(project, false, 0, 0, &begin, &end);
    return ReaperDropTime(begin, end, static_cast<int>(point.x - NSMinX(bounds)),
                          static_cast<int>(NSWidth(bounds)));
}

NSDragOperation UpdateDrop(NSView* view, SEL selector, id<NSDraggingInfo> drag)
{
    if (!HasTransfer(drag)) {
        const auto inherited = reinterpret_cast<DragOperation>(class_getMethodImplementation(originalClass, selector));
        return class_getInstanceMethod(originalClass, selector) ? inherited(view, selector, drag) : NSDragOperationNone;
    }
    return (drag.draggingSourceOperationMask & NSDragOperationCopy) && DropTime(view, drag, CurrentProject())
        ? NSDragOperationCopy : NSDragOperationNone;
}

BOOL FinishDrop(NSView* view, SEL selector, id<NSDraggingInfo> drag)
{
    if (!HasTransfer(drag)) {
        const auto inherited = reinterpret_cast<DragResult>(class_getMethodImplementation(originalClass, selector));
        return class_getInstanceMethod(originalClass, selector) && inherited(view, selector, drag);
    }
    auto* project = CurrentProject();
    const auto time = DropTime(view, drag, project);
    if (!time || !(drag.draggingSourceOperationMask & NSDragOperationCopy)) return NO;
    if (selector == @selector(prepareForDragOperation:)) return YES;
    try {
        const auto path = TransferPath(drag);
        const auto global = [view.window convertPointToScreen:drag.draggingLocation];
        const auto desktopTop = NSMaxY(NSScreen.screens.firstObject.frame);
        int part = 0;
        auto* track = api.GetTrackFromPoint(static_cast<int>(global.x),
                                            static_cast<int>(desktopTop - global.y), &part);
        const int index = track ? static_cast<int>(api.GetMediaTrackInfo_Value(track, "IP_TRACKNUMBER")) - 1 : -1;
        if (!path.empty() && Import(path, project, *time, index)) return YES;
    } catch (...) {
    }
    Report("clip_drop", "nothing imported");
    return NO;
}

// Extend this view's registered types without changing ordinary REAPER drops.
void RemoveDropTarget()
{
    if (!hookedView) return;
    [hookedView unregisterDraggedTypes];
    if (originalTypes.count) [hookedView registerForDraggedTypes:originalTypes];
    object_setClass(hookedView, originalClass);
    [originalTypes release];
    [hookedView release];
    originalTypes = nil;
    hookedView = nil;
    objc_disposeClassPair(dropClass);
    originalClass = dropClass = Nil;
}

void AddDropTarget()
{
    if (!findView) {
        id delegate = NSApp.delegate;
        const SEL selector = sel_registerName("swellGetAPPAPIFunc");
        if (![delegate respondsToSelector:selector]) return;
        using GetProvider = SwellProvider (*)(id, SEL);
        const auto provider = reinterpret_cast<GetProvider>([delegate methodForSelector:selector])(delegate, selector);
        if (!provider || provider(nullptr) != reinterpret_cast<void*>(0x100)) return;
        findView = reinterpret_cast<FindView>(provider("GetDlgItem"));
    }
    if (!findView) return;
    auto* view = static_cast<NSView*>(findView(reaperHost->hwnd_main, ArrangeViewId));
    if (view == hookedView) return;
    RemoveDropTarget();
    if (![view isKindOfClass:NSView.class]) return;
    Class base = object_getClass(view);
    Class subclass = objc_allocateClassPair(base, "HarkenReaperArrangeDropView", 0);
    if (!subclass) return;
    const char* operationEncoding = @encode(NSDragOperation);
    const auto operationSignature = std::string(operationEncoding) + "@:@";
    const auto resultSignature = std::string(@encode(BOOL)) + "@:@";
    class_addMethod(subclass, @selector(draggingEntered:), reinterpret_cast<IMP>(UpdateDrop), operationSignature.c_str());
    class_addMethod(subclass, @selector(draggingUpdated:), reinterpret_cast<IMP>(UpdateDrop), operationSignature.c_str());
    class_addMethod(subclass, @selector(prepareForDragOperation:), reinterpret_cast<IMP>(FinishDrop), resultSignature.c_str());
    class_addMethod(subclass, @selector(performDragOperation:), reinterpret_cast<IMP>(FinishDrop), resultSignature.c_str());
    objc_registerClassPair(subclass);

    hookedView = [view retain];
    originalTypes = [view.registeredDraggedTypes copy];
    originalClass = base;
    dropClass = subclass;
    object_setClass(view, subclass);
    [view registerForDraggedTypes:[(originalTypes ?: @[]) arrayByAddingObject:TransferType()]];
    Report("clip_drop_hook", "arrange");
}

} // namespace
} // namespace harken::reaper

int RegisterMacProjectBridge(reaper_plugin_info_t* host);

extern "C" int ReaperPluginEntry(void*, reaper_plugin_info_t* host)
{
    if (host && (host->caller_version != harken::reaper::ReaperPluginVersion || !host->Register || !host->GetFunc))
        return 0;
    const int projectBridge = RegisterMacProjectBridge(host);
    if (!harken::clippackage::AppEnabled) return projectBridge;
    using namespace harken::reaper;
    if (!host) {
        if (reaperHost) reaperHost->Register("-timer", reinterpret_cast<void*>(AddDropTarget));
        RemoveDropTarget();
        findView = nullptr;
        reaperHost = nullptr;
        apiLoaded = false;
        return 0;
    }
    reaperHost = host;
    if (LoadReaper() && host->Register("timer", reinterpret_cast<void*>(AddDropTarget))) return 1;
    reaperHost = nullptr;
    apiLoaded = false;
    return 0;
}
