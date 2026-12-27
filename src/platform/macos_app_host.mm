// macOS application host.
//
// This is the macOS counterpart of WindowsMain.cpp's WinMain: it owns the
// NSApplication, the Cocoa window, the OpenGL context and the ImGui backends,
// and each frame it calls the product UI that the Windows build calls:
// RenderUI(AppState&) from src/main.cpp.
//
// Product UI belongs in main.cpp, which both platforms share.

#ifdef __APPLE__

// AppKit's CarbonCore/Finder.h also declares a FolderInfo; the product's
// Database.h uses that name for its folder tree, so rename the SDK one.
#define FolderInfo MacOSLegacyFolderInfo
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#undef FolderInfo
#import <OpenGL/gl.h>
#import <OpenGL/OpenGL.h>

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_osx.h"
#include "macos_viewports.h"

#include "AppState.h"
#include "AIEngine.h"
#include "platform/filesystem.h"
#include "AudioDragCard.h"
#include "plugins/PluginPackageName.h"

bool HoldExitForPlugins();
void ShutdownMacPlugins();
bool ConsumePluginLibraryChange();
void FinishMacPluginExit() {
    // Host::Frame still owns the plugin list and the GL context.
    dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}
void* MacPluginWindowAt(int x,int y) {
    NSPoint point = NSMakePoint(x, NSMaxY(NSScreen.screens.firstObject.frame)-y);
    NSInteger number = [NSWindow windowNumberAtPoint:point belowWindowWithWindowNumber:0];
    return (__bridge void*)[NSApp windowWithWindowNumber:number];
}

#include "BackfillWorkerPool.h"
#include "ConsentManager.h"
#include "CoverCachedKeyItemBuilder.h"
#include "CoverKeyCachePersistenceWorkflow.h"
#include "CoverModule.h"
#include "DatabaseWindowTitle.h"
#include "FileBrowser.h"
#include "FileInfoPanel.h"
#include "FramePacing.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "ModuleUI.h"
#include "PlaybackHistoryStateAdapter.h"
#include "RelinkWorkflow.h"
#include "StartupWebUi.h"
#include "Theme.h"
#include "AppearanceFrame.h"
#include "UIRenderer.h"
#include "Utils.h"
#include "Version.h"
#include "WindowsMain.h"
#include "clippackage/ReaperDropPlan.h"
#include "clippackage/ClipPackageFormat.h"
#include "clippackage/ReaperProject.h"
#include "platform/reaper_project_macos.h"
#include "platform/harken_user_data_layout.h"
#include "macos_startup_progress.h"
#include "macos_consent.h"
#include "platform/shim_window.h"
#include "platform/macos_global_hotkey.h"
#include "platform/system.h"
#include "platform/text_encoding.h"
#include "ui/UiScale.h"
#include "WorkerThreadPolicy.h"
#include "sqlite3.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>
extern "C" void HarkenOsxFlushPendingText();

// Defined in src/main.cpp: the resolved settings and ImGui layout files the
// product reads and writes. The Windows host sets them in WinMain.
extern std::string g_appSettingsPathUtf8;
extern std::string g_imguiIniPathUtf8;
void ReleaseSpectrogramUploadBuffers();

// Input probe: with HARKEN_UI_INPUT_PROBE=1 in the environment the host prints
// what ImGui actually received each frame, which is how a missing input path is
// told apart from a UI that ignores input.
static void ProbeInput(const ImGuiIO& io) {
    static ImVec2 lastPos(-1.0f, -1.0f);
    static bool lastDown[3] = {false, false, false};
    const bool moved = io.MousePos.x != lastPos.x || io.MousePos.y != lastPos.y;
    const bool changed = moved || io.MouseDown[0] != lastDown[0] || io.MouseDown[1] != lastDown[1] ||
                         io.MouseDown[2] != lastDown[2];
    if (!changed) return;
    std::fprintf(stderr,
                 "[probe] frame=%d pos=(%.1f,%.1f) down=(%d,%d,%d) wheel=(%.2f,%.2f) keys=%d text=%d wantKb=%d wantMouse=%d\n",
                 ImGui::GetFrameCount(), io.MousePos.x, io.MousePos.y, io.MouseDown[0] ? 1 : 0,
                 io.MouseDown[1] ? 1 : 0, io.MouseDown[2] ? 1 : 0, io.MouseWheel, io.MouseWheelH,
                 io.InputQueueCharacters.Size, static_cast<int>(io.WantTextInput) + 0,
                 io.WantCaptureKeyboard ? 1 : 0, io.WantCaptureMouse ? 1 : 0);
    std::fflush(stderr);
    lastPos = io.MousePos;
    lastDown[0] = io.MouseDown[0];
    lastDown[1] = io.MouseDown[1];
    lastDown[2] = io.MouseDown[2];
}

// Cocoa reports layout in points. Backing density is handled by the renderer.
static float MainWindowUiDpiScale() { return 1.0f; }

// Theme probe: HARKEN_THEME_PROBE=1 prints the palette the frame actually
// paints with, so an evidence run can be checked token by token against the
// Windows baseline instead of eyeballing a screenshot.
static void ProbeTheme(const AppState& state) {
    if (!std::getenv("HARKEN_THEME_PROBE")) return;
    const ThemeColorScheme& cs = ThemeColors::current();
    const ImGuiStyle& style = ImGui::GetStyle();
    auto hex = [](const ImVec4& c) {
        return (unsigned)((int)(c.x * 255.0f + 0.5f) << 16) |
               (unsigned)((int)(c.y * 255.0f + 0.5f) << 8) |
               (unsigned)(int)(c.z * 255.0f + 0.5f);
    };
    // Include draft, restore and commit transitions without logging every frame.
    static std::string previous;
    const auto& families = state.settings.uiFontFamilies;
    char sample[256];
    std::snprintf(sample, sizeof(sample),
        "theme=%d preview=%d reading=%.0f list=%.0f families=%d%d%d scale=%d clear=#%06x",
        static_cast<int>(state.settings.theme), int(harken::settings::AppearancePreview().Active()),
        GetMenuUIFont()->LegacySize, GetUIListFont()->LegacySize, int(families.chinese),
        int(families.english), int(families.numerals), state.settings.uiScalePercent, hex(GetThemeClearColor()));
    if (previous == sample) return;
    previous = sample;
    std::fprintf(stderr, "[appearance] frame=%d %s\n", ImGui::GetFrameCount(), sample);
    std::fprintf(stderr,
                 "[theme] theme=%d useCustomColors=%d customized=%d light=%d\n",
                 static_cast<int>(state.settings.theme),
                 state.settings.useCustomColors ? 1 : 0,
                 ThemeColors::customized() ? 1 : 0,
                 ThemeColors::isLightChromeTheme(cs) ? 1 : 0);
    std::fprintf(stderr, "[theme] scheme mainWindowBG=#%06x resultsBG=#%06x toolbarBG=#%06x menuBarBG=#%06x\n",
                 hex(cs.mainWindowBG), hex(cs.resultsBG), hex(cs.toolbarBG), hex(cs.menuBarBG));
    std::fprintf(stderr, "[theme] scheme accent=#%06x text=#%06x resultsText=#%06x secondaryText=#%06x\n",
                 hex(cs.toolbarAccent), hex(cs.interfaceText), hex(cs.resultsText),
                 hex(cs.resultsSecondaryText));
    std::fprintf(stderr, "[theme] scheme waveformBG=#%06x waveform=#%06x waveSecondary=#%06x playhead=#%06x\n",
                 hex(cs.waveformBG), hex(cs.waveformColor), hex(cs.waveformSecondaryColor),
                 hex(cs.waveformPositionLine));
    std::fprintf(stderr, "[theme] style WindowBg=#%06x ChildBg=#%06x Text=#%06x HeaderActive=#%06x CheckMark=#%06x\n",
                 hex(style.Colors[ImGuiCol_WindowBg]), hex(style.Colors[ImGuiCol_ChildBg]),
                 hex(style.Colors[ImGuiCol_Text]), hex(style.Colors[ImGuiCol_HeaderActive]),
                 hex(style.Colors[ImGuiCol_CheckMark]));
    std::fprintf(stderr, "[theme] globals waveform=%08x waveformBg=%08x waveformRms=%08x\n",
                 g_waveformColor, g_waveformBgColor, g_waveformRmsColor);
    std::fflush(stderr);
}

namespace {
// Only the SDK's synchronous files() callback uses this modal drag state.
// Normal Finder/DAW source and destination sessions stay asynchronous.
struct PluginFileDrag {
    std::function<bool(int,int)> hit;
    bool finished=false, internal=false, external=false;
    bool Over(id<NSDraggingInfo> sender) const {
        NSPoint pos = [sender.draggingDestinationWindow convertPointToScreen:sender.draggingLocation];
        ImVec2 at = ImGui_ImplOSX_DesktopPoint(pos.x,pos.y);
        return hit((int)at.x,(int)at.y);
    }
};
PluginFileDrag* pluginDrag = nullptr;
using AudioCard = HarkenSearch::AudioDragCard::CardSpec;

NSColor* DragColor(std::uint32_t rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                             green:((rgb >> 8) & 255) / 255.0
                              blue:(rgb & 255) / 255.0 alpha:1];
}

// AppKit owns the drag pixels after start, so only the immutable preview is
// captured. The optional REAPER clip-package writer never uses this renderer.
NSImage* MacAudioDragImage(const AudioCard& card, NSURL* url) {
    using namespace HarkenSearch::AudioDragCard;
    const bool stack = card.itemCount > 1;
    const NSSize size = NSMakeSize(kCardWidth + (stack ? kStackSecondX : 0),
                                   kCardHeight + (stack ? kStackSecondY : 0));
    NSString* title = [NSString stringWithUTF8String:Platform::TextEncoding::WideToUtf8Strict(card.fileName).c_str()];
    if (!title.length) title = url.lastPathComponent;
    NSString* count = stack ? [NSString stringWithFormat:@"×%d", card.itemCount] : @"";
    const auto envelope = card.envelope;
    return [NSImage imageWithSize:size flipped:YES drawingHandler:^BOOL(NSRect) {
        auto layer = [](CGFloat x, CGFloat y, std::uint32_t fill, std::uint32_t border) {
            NSRect rect = NSMakeRect(x + .5, y + .5, kCardWidth - 1, kCardHeight - 1);
            NSBezierPath* shape = [NSBezierPath bezierPathWithRoundedRect:rect
                                                                xRadius:kCardRadius yRadius:kCardRadius];
            [DragColor(fill) setFill];
            [shape fill];
            [DragColor(border) setStroke];
            [shape stroke];
        };
        if (stack) {
            layer(kStackSecondX, kStackSecondY, kStackSecondFill, kStackSecondBorder);
            layer(kStackFirstX, kStackFirstY, kStackFirstFill, kStackFirstBorder);
        }
        layer(0, 0, kSurfaceFill, kSurfaceBorder);
        const CGFloat center = kPaddingTop + kWaveHeight * .5;
        const CGFloat width = kCardWidth - 2 * kPaddingX;
        [DragColor(kWaveCenter) setStroke];
        [NSBezierPath strokeLineFromPoint:NSMakePoint(kPaddingX, center)
                                  toPoint:NSMakePoint(kPaddingX + width, center)];
        NSBezierPath* bars = [NSBezierPath bezierPath];
        bars.lineWidth = 1.5;
        bars.lineCapStyle = NSLineCapStyleRound;
        for (size_t i = 0; i < envelope.size(); ++i) {
            CGFloat x = kPaddingX + (i + .5) * width / envelope.size();
            CGFloat half = std::max(.35, envelope[i] * (kWaveHeight * .5 - .5));
            [bars moveToPoint:NSMakePoint(x, center - half)];
            [bars lineToPoint:NSMakePoint(x, center + half)];
        }
        [DragColor(kWaveBar) setStroke];
        [bars stroke];
        NSMutableParagraphStyle* style = [[[NSMutableParagraphStyle alloc] init] autorelease];
        style.lineBreakMode = NSLineBreakByTruncatingMiddle;
        NSDictionary* caption = @{NSFontAttributeName:[NSFont systemFontOfSize:11 weight:NSFontWeightMedium],
                                  NSForegroundColorAttributeName:DragColor(kNameText),
                                  NSParagraphStyleAttributeName:style};
        NSDictionary* badge = @{NSFontAttributeName:[NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightSemibold],
                                NSForegroundColorAttributeName:DragColor(kCountText)};
        CGFloat badgeWidth = stack ? std::ceil([count sizeWithAttributes:badge].width) : 0;
        CGFloat top = kPaddingTop + kWaveHeight + kCaptionGap;
        [title drawInRect:NSMakeRect(kPaddingX, top, width - badgeWidth - (stack ? 5 : 0), 16)
           withAttributes:caption];
        if (stack) [count drawAtPoint:NSMakePoint(kPaddingX + width - badgeWidth, top) withAttributes:badge];
        return YES;
    }];
}
} // namespace

// Start with vsync until the saved frame limit has been loaded.
@interface HarkenAppOpenGLView : NSOpenGLView <NSDraggingSource> {
    std::shared_ptr<const void> _dragTransfer;
    BOOL _draggingFile;
    NSTimer* _dragHideTimer; // run loop owns it until invalidation
    BOOL _hideDuringDrag;
    BOOL _hiddenByDrag;
}
- (BOOL)startFileDrag:(NSArray<NSURL*>*)urls forReaper:(BOOL)forReaper
                     event:(NSEvent*)event transfer:(std::shared_ptr<const void>)transfer card:(const AudioCard*)card;
@end

@implementation HarkenAppOpenGLView

- (void)prepareOpenGL {
    [super prepareOpenGL];
    GLint swapInterval = 1;
    [[self openGLContext] setValues:&swapInterval forParameter:NSOpenGLContextParameterSwapInterval];
}

- (BOOL)acceptsFirstResponder {
    return NO;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    (void)event;
    return YES;
}

- (BOOL)isOpaque {
    return YES;
}

- (BOOL)startFileDrag:(NSArray<NSURL*>*)urls forReaper:(BOOL)forReaper
                     event:(NSEvent*)event transfer:(std::shared_ptr<const void>)transfer card:(const AudioCard*)card {
    if (_draggingFile || urls.count == 0) return NO;
    // REAPER's clip drop reads one item; every other drag carries one file URL per item.
    if (forReaper && urls.count != 1) return NO;
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    NSImage* preview = card ? MacAudioDragImage(*card, urls.firstObject) : nil;
    NSMutableArray<NSDraggingItem*>* items = [NSMutableArray arrayWithCapacity:urls.count];
    for (NSUInteger i = 0; i < urls.count; ++i) {
        NSURL* url = urls[i];
        id<NSPasteboardWriting> writer = url;
        if (forReaper) {
            NSPasteboardItem* item = [[[NSPasteboardItem alloc] init] autorelease];
            NSString* type = [NSString stringWithUTF8String:harken::clippackage::ReaperDropPasteboardType];
            [item setString:url.absoluteString forType:type];
            writer = item;
        }
        NSDraggingItem* item = [[[NSDraggingItem alloc] initWithPasteboardWriter:writer] autorelease];
        if (preview) {
            // One visible stack, but one distinct pasteboard writer per file.
            NSImage* image = i == 0 ? preview : [NSImage imageWithSize:NSMakeSize(1, 1)
                flipped:NO drawingHandler:^BOOL(NSRect) { return YES; }];
            NSSize size = image.size;
            [item setDraggingFrame:NSMakeRect(point.x + HarkenSearch::AudioDragCard::kCursorGap,
                                              point.y - size.height, size.width, size.height) contents:image];
        } else {
            NSImage* icon = [[NSWorkspace sharedWorkspace] iconForFile:url.path];
            [item setDraggingFrame:NSMakeRect(point.x - 16, point.y - 16, 32, 32) contents:icon];
        }
        [items addObject:item];
    }

    _draggingFile = YES;
    _dragTransfer = std::move(transfer);
    _hiddenByDrag = NO;
    _hideDuringDrag = !pluginDrag && card && card->hideMainDelayMs > 0;
    NSDraggingSession* session = [self beginDraggingSessionWithItems:items event:event source:self];
    if (session) {
        if (preview) session.draggingFormation = NSDraggingFormationNone;
        if (_draggingFile && _hideDuringDrag) {
            _dragHideTimer = [NSTimer timerWithTimeInterval:card->hideMainDelayMs / 1000.0
                target:self selector:@selector(hideForFileDrag:) userInfo:nil repeats:NO];
            [[NSRunLoop mainRunLoop] addTimer:_dragHideTimer forMode:NSRunLoopCommonModes];
        }
        return YES;
    }
    _hideDuringDrag = NO;
    _dragTransfer.reset();
    _draggingFile = NO;
    return NO;
}

- (void)hideForFileDrag:(NSTimer*)timer {
    if (timer != _dragHideTimer) return;
    _dragHideTimer = nil;
    if (_draggingFile && _hideDuringDrag && self.window.visible && !self.window.miniaturized) {
        _hiddenByDrag = YES;
        [self.window miniaturize:nil];
    }
}

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    if (pluginDrag) return NSDragOperationCopy;
    return context == NSDraggingContextOutsideApplication ? NSDragOperationCopy : NSDragOperationNone;
}

- (void)draggingSession:(NSDraggingSession*)session endedAtPoint:(NSPoint)point
              operation:(NSDragOperation)operation {
    if (pluginDrag) {
        pluginDrag->external = !pluginDrag->internal && operation != NSDragOperationNone;
        pluginDrag->finished = true;
    }
    _dragTransfer.reset();
    _draggingFile = NO;
    [_dragHideTimer invalidate];
    _dragHideTimer = nil;
    if (operation == NSDragOperationNone && _hiddenByDrag) {
        [self.window deminiaturize:nil];
    } else if (operation != NSDragOperationNone && _hideDuringDrag && !_hiddenByDrag) {
        [self.window miniaturize:nil];
    }
    _hiddenByDrag = NO;
    _hideDuringDrag = NO;
    if (!ImGui::GetCurrentContext()) return;
    // AppKit keeps mouse moves away from the view during the session, so report
    // where the drag really ended before releasing the button; otherwise the
    // release lands on the row the drag started from.
    if (self.window) {
        const ImVec2 desktop = ImGui_ImplOSX_DesktopPoint(point.x, point.y);
        ImGui::GetIO().AddMousePosEvent(desktop.x, desktop.y);
    }
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
}

@end

// The left-button drag event AppKit needs to start a drag from our view. The
// frame that decides to drag runs from the render timer, so NSApp.currentEvent
// can be something else by then (the app was just activated by this press, or
// a processed copy took a moment to render). While the button is still down,
// stand in a drag event at the current pointer in the same window.
static NSEvent* MacFileDragEvent(NSView** outView) {
    if (!(NSEvent.pressedMouseButtons & 1)) return nil;
    NSEvent* current = NSApp.currentEvent;
    NSWindow* window = current.window ? current.window : (NSApp.keyWindow ? NSApp.keyWindow : NSApp.mainWindow);
    NSView* view = window.contentView;
    if (![view isKindOfClass:[HarkenAppOpenGLView class]]) return nil;
    *outView = view;
    if (current.type == NSEventTypeLeftMouseDragged && current.window == window) return current;
    return [NSEvent mouseEventWithType:NSEventTypeLeftMouseDragged
                              location:[window mouseLocationOutsideOfEventStream]
                         modifierFlags:NSEvent.modifierFlags
                             timestamp:NSProcessInfo.processInfo.systemUptime
                          windowNumber:window.windowNumber
                               context:nil
                           eventNumber:0
                            clickCount:1
                              pressure:1.0];
}

static bool StartMacFileDrag(const std::vector<std::string>& paths, bool reaperTransfer,
                             std::shared_ptr<const void> transfer, const AudioCard* card = nullptr) {
    NSView* view = nil;
    NSEvent* event = paths.empty() ? nil : MacFileDragEvent(&view);
    if (!event) return false;
    NSMutableArray<NSURL*>* urls = [NSMutableArray arrayWithCapacity:paths.size()];
    for (const auto& path : paths) {
        NSString* filename = [NSString stringWithUTF8String:path.c_str()];
        if (filename.length == 0) return false;
        [urls addObject:[NSURL fileURLWithPath:filename]];
    }
    return [(HarkenAppOpenGLView*)view startFileDrag:urls
                                          forReaper:reaperTransfer event:event
                                           transfer:std::move(transfer) card:card];
}

// Every file the shared row, browser and Similar Sounds drags hand over, in one session.
bool StartMacAudioFileDrags(const std::vector<std::string>& paths, const AudioCard& card) {
    return StartMacFileDrag(paths, false, {}, &card);
}

bool StartMacPluginFileDrag(const std::vector<std::string>& paths, const AudioCard& card,
                            std::function<bool(int,int)> hit, bool& dropped) {
    if (pluginDrag) return false;
    PluginFileDrag drag{std::move(hit)};
    pluginDrag = &drag;
    if (StartMacFileDrag(paths,false,{},&card)) {
        while (!drag.finished) {
            @autoreleasepool {
                NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                    untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]
                    inMode:NSDefaultRunLoopMode dequeue:YES];
                if (event) [NSApp sendEvent:event];
            }
        }
    }
    pluginDrag = nullptr;
    dropped = drag.internal;
    return drag.external;
}

bool StartMacClipPackageDrag(const std::string& path, bool reaperTransfer,
                            std::shared_ptr<const void> transfer) {
    return harken::clippackage::AppEnabled &&
           StartMacFileDrag({path}, reaperTransfer, std::move(transfer));
}

MacReaperClipDropInstall InstallMacReaperClipDrop() {
    if (!harken::clippackage::AppEnabled && !harken::reaper_project::AppEnabled) return MacReaperClipDropInstall::Failed;
    if ([NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.cockos.reaper"].count)
        return MacReaperClipDropInstall::ReaperRunning;
    NSURL* source = [NSBundle.mainBundle.builtInPlugInsURL URLByAppendingPathComponent:@"reaper_harken.dylib"];
    if (!source) return MacReaperClipDropInstall::Failed;
    NSData* extension = [NSData dataWithContentsOfURL:source];
    if (!extension.length) return MacReaperClipDropInstall::Failed;
    NSFileManager* files = NSFileManager.defaultManager;
    const auto resources = Platform::ReaperMac::ResourceDirectory();
    if (!resources.is_absolute()) return MacReaperClipDropInstall::Failed;
    NSURL* directory = [NSURL fileURLWithFileSystemRepresentation:(resources / "UserPlugins").c_str()
                                                     isDirectory:YES relativeToURL:nil];
    if (!directory || ![files createDirectoryAtURL:directory withIntermediateDirectories:YES
                                      attributes:nil error:nullptr]) return MacReaperClipDropInstall::Failed;
    NSURL* destination = [directory URLByAppendingPathComponent:source.lastPathComponent];
    return [extension writeToURL:destination options:NSDataWritingAtomic error:nullptr]
        ? MacReaperClipDropInstall::Installed : MacReaperClipDropInstall::Failed;
}


struct FinderDropImportResult {
    int imported = 0;
    int existing = 0;
    int failed = 0;
};

struct FinderDropImport {
    std::string databasePath;
    int64_t databaseGeneration = 0;
    std::vector<std::string> folders;
    std::string firstPath;
    std::atomic<bool> stopRequested{false};
    std::future<FinderDropImportResult> result;
};

static FinderDropImport g_finderDropImport;

static FinderDropImportResult ImportFinderDropFiles(
    Database& database, const std::vector<std::string>& paths,
    const std::atomic<bool>* stopRequested = nullptr) {
    FinderDropImportResult result;
    for (const auto& path : paths) {
        if (stopRequested && stopRequested->load()) break;
        if (database.fileExists(path)) {
            ++result.existing;
            continue;
        }
        AudioRecord record;
        if (Database::readAudioRecordMetadataSnapshot(path, record) && database.addExplicitLibraryFile(record)) {
            ++result.imported;
        } else {
            ++result.failed;
        }
    }
    return result;
}

static void ShowFinderDropScanConfirmation(AppState& state, std::vector<std::string> folders) {
    state.pendingScanIsDirectDriveRootDrop = false;
    state.pendingScanFolders = std::move(folders);
    state.scanDialogAutoStart = false;
    state.showScanDialog = true;
}

static void ApplyFinderDropImportResult(
    AppState& state, const FinderDropImportResult& result, const std::string& firstPath) {
    state.scanDropImportedCount = result.imported;
    state.scanDropExistingCount = result.existing;
    state.scanDropFailedCount = result.failed;
    state.lastDropFirstPath = firstPath;
    state.lastDropTick = Platform::MonotonicMilliseconds();
    state.showScanDropNotice = true;
    if (result.imported > 0) state.needsDatabaseRefresh = true;
}

static void PumpFinderDropImport(AppState& state) {
    auto& import = g_finderDropImport;
    if (!import.result.valid()) return;
    const bool sameDatabase = !state.dbSwitchInProgress && state.database.isOpen() &&
        state.backfillDbGeneration == import.databaseGeneration &&
        state.database.getMainDbPath() == import.databasePath;
    if (!sameDatabase) import.stopRequested.store(true);
    if (state.isScanning.load() ||
        import.result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;

    const auto result = import.result.get();
    if (!sameDatabase || import.stopRequested.load()) return;
    if (result.imported > 0) state.database.bumpDataRevision();
    ApplyFinderDropImportResult(state, result, import.firstPath);
    ShowFinderDropScanConfirmation(state, std::move(import.folders));
}

@interface HarkenAppWindow : NSWindow <NSDraggingDestination>
@property (nonatomic, assign, readonly) BOOL finderDropHover;
@end

@interface HarkenAppWindow ()
@property (nonatomic, assign, readwrite) BOOL finderDropHover;
@end

@implementation HarkenAppWindow

- (void)sendEvent:(NSEvent*)event {
    const auto mask = NSEventMaskFromType(event.type);
    constexpr auto interaction = NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskFlagsChanged |
        NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown | NSEventMaskOtherMouseDown |
        NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDragged |
        NSEventMaskScrollWheel | NSEventMaskMagnify;
    if (g_appState && (mask & (interaction | NSEventMaskMouseMoved))) {
        g_appState->lastInputTime = std::chrono::steady_clock::now();
        if (mask & interaction) g_appState->lastInteractTime = g_appState->lastInputTime;
    }
    [super sendEvent:event];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    return [self draggingUpdated:sender];
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
    if (pluginDrag) return pluginDrag->Over(sender) ? NSDragOperationCopy : NSDragOperationNone;
    self.finderDropHover = ([sender draggingSourceOperationMask] & NSDragOperationCopy) != 0 &&
        [[sender draggingPasteboard] availableTypeFromArray:@[NSPasteboardTypeFileURL]] != nil;
    return self.finderDropHover ? NSDragOperationCopy : NSDragOperationNone;
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
    self.finderDropHover = NO;
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender {
    self.finderDropHover = NO;
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
    return [self draggingUpdated:sender] == NSDragOperationCopy;
}

- (void)showFinderDropNotice:(const char*)message {
    if (self.attachedSheet) return;
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = [NSString stringWithUTF8String:message];
    [alert addButtonWithTitle:[NSString stringWithUTF8String:L(Close)]];
    [alert beginSheetModalForWindow:self completionHandler:nil];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    self.finderDropHover = NO;
    if (pluginDrag) {
        pluginDrag->internal = pluginDrag->Over(sender);
        return pluginDrag->internal;
    }
    if (!g_appState || ([sender draggingSourceOperationMask] & NSDragOperationCopy) == 0) return NO;
    NSArray<NSURL*>* urls = [[sender draggingPasteboard] readObjectsForClasses:@[[NSURL class]]
        options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (urls.count == 0) return NO;
    AppState& state = *g_appState;
    if (urls.count == 1 && harken::plugins::IsPackageName(urls.firstObject.path.UTF8String ?: "")) {
        state.pluginPackages.emplace_back(urls.firstObject.path.UTF8String);
        return YES;
    }
    if (state.isScanning.load() || g_finderDropImport.result.valid()) {
        [self showFinderDropNotice:L(ScanUi_FinderDropBusy)];
        return NO;
    }
    if (state.dbSwitchInProgress || !state.database.isOpen()) return NO;

    std::vector<std::string> folders;
    std::vector<std::string> audioFiles;
    for (NSURL* url in urls) {
        const char* path = url.path.UTF8String;
        if (!path || !*path) continue;
        NSNumber* isDirectory = nil;
        if ([url getResourceValue:&isDirectory forKey:NSURLIsDirectoryKey error:nil] && isDirectory.boolValue) {
            folders.emplace_back(path);
            continue;
        }
        const char* extension = url.pathExtension.UTF8String;
        if (extension && *extension && FileBrowser::isAudioFile(std::string(".") + extension)) {
            audioFiles.emplace_back(path);
        }
    }
    if (folders.empty() && audioFiles.empty()) {
        [self showFinderDropNotice:L(ScanUi_FinderDropUnsupported)];
        return NO;
    }
    // Match the Windows drop route for large file-only selections.
    constexpr size_t kDirectFileDropLimit = 200;
    if (folders.empty() && audioFiles.size() > kDirectFileDropLimit) {
        std::unordered_set<std::string> seenFolders;
        for (const auto& path : audioFiles) {
            auto parent = PathToUtf8(Utf8ToPath(path).parent_path());
            if (seenFolders.insert(parent).second) folders.push_back(std::move(parent));
        }
        audioFiles.clear();
    }
    if (!folders.empty() && audioFiles.size() > kDirectFileDropLimit) {
        auto& import = g_finderDropImport;
        import.databasePath = state.database.getMainDbPath();
        import.databaseGeneration = state.backfillDbGeneration;
        import.folders = std::move(folders);
        import.firstPath = audioFiles.front();
        import.stopRequested.store(false);
        import.result = std::async(std::launch::async,
            [databasePath = import.databasePath, files = std::move(audioFiles)] {
                Database database;
                if (!database.open(databasePath)) {
                    return FinderDropImportResult{0, 0, static_cast<int>(files.size())};
                }
                return ImportFinderDropFiles(database, files, &g_finderDropImport.stopRequested);
            });
        return YES;
    }
    if (!folders.empty()) ShowFinderDropScanConfirmation(state, std::move(folders));
    if (!audioFiles.empty()) {
        ApplyFinderDropImportResult(
            state, ImportFinderDropFiles(state.database, audioFiles), audioFiles.front());
    }
    return YES;
}

@end

using Platform::MacOS::StartupProgress;

// The deferred refresh runs once per opened library. Leave dbSwitchJustCompleted
// available to the cover cache, and never query a connection mid-switch.
static void UpdateDatabaseWindowTitle(NSWindow* window, AppState& state) {
    if (state.dbSwitchInProgress || !state.database.isOpen()) return;
    const auto title = BuildDatabaseWindowTitleUtf8(state.currentDbPathUtf8, state.database.getFileCount());
    [window setTitle:[NSString stringWithUTF8String:title.c_str()]];
}
using StartupPhase = StartupProgress::Phase;
using HarkenSearch::StartupWebUi::BuildFlashUiWelcomeHtml;
using HarkenSearch::StartupWebUi::BuildFlashUiLoadingHtml;
using HarkenSearch::StartupWebUi::BuildProgressScript;

static NSString* StartupWebString(const std::wstring& text) {
    return [NSString stringWithUTF8String:Platform::TextEncoding::WideToUtf8Strict(text).c_str()];
}

static LStr StartupPhaseText(StartupPhase phase, bool hasCovers) {
    switch (phase) {
        case StartupPhase::OpenDatabase: return LStr::Splash_StageMountIntegrity;
        case StartupPhase::WaitForDatabase: return LStr::Splash_StageWaitDb;
        case StartupPhase::PrepareLibrary: return LStr::Splash_StagePrepLib;
        case StartupPhase::StartSearch: return LStr::Splash_StageBgWorkers;
        case StartupPhase::WaitForResults: return LStr::Splash_StagePrepLib;
        case StartupPhase::PrepareCovers: return LStr::Splash_StageCoverWarm;
        case StartupPhase::WarmCovers:
            return hasCovers ? LStr::Splash_WarmFirstCover : LStr::Splash_PrepareCoverList;
        case StartupPhase::Ready: return LStr::Done;
        default: return LStr::Splash_StageAlmostReady;
    }
}

static std::vector<CoverModule::CoverItem> CollectStartupCovers(const AppState& state) {
    constexpr size_t coverLimit = 12;
    std::vector<CoverModule::CoverItem> covers;
    for (const auto& facet : state.currentCoverFacets) {
        CoverModule::CoverItem cover;
        cover.key = facet.key;
        cover.kind = facet.isEmbedded ? CoverModule::CoverKind::EmbeddedCover
                                      : CoverModule::CoverKind::FolderCover;
        if (facet.isEmbedded)
            cover.filePathUtf8 = facet.path;
        else
            cover.folderPathUtf8 = facet.path;
        cover.folderCoverSrcPathUtf8 = facet.sourcePath;
        if (!aura::cover_wall::IsRealCoverWallItemCandidate(cover)) continue;
        covers.push_back(std::move(cover));
        if (covers.size() == coverLimit) break;
    }
    if (covers.empty()) {
        const auto count = std::min(state.searchResults.size(), size_t{128});
        aura::cover_wall::BuildCoverWallItemsFromCachedKeys(
            std::vector<AudioRecord>(state.searchResults.begin(), state.searchResults.begin() + count),
            covers);
        if (covers.size() > coverLimit) covers.resize(coverLimit);
    }
    return covers;
}

@interface HarkenAppDelegate : NSObject
    <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKScriptMessageHandler> {
    std::unique_ptr<AppState> _appState;
    aura::playback::PlayStatsGate _playStatsGate;
    std::uint64_t _playStatsLoadToken;
    StartupProgress _startup;
    int64_t _deferredUcsStartupGeneration;
    StartupProgress::Clock::time_point _startupDeadline;
    std::vector<CoverModule::CoverItem> _startupCovers;
    int _reportedStartupPhase;
    int _webStartupPhase;
    NSView* _startupBackdrop;
    NSColor* _startupWindowBackground;
    WKWebView* _welcomeWebView;
    WKWebView* _loadingWebView;
    BOOL _welcomeContinued;
    BOOL _loadingPageReady;
    BOOL _finalProgressApplied;
    StartupProgress::Clock::time_point _finalProgressAt;
    BOOL _reopenLibrary;
    GLint _swapInterval;
}
@property (nonatomic, strong) HarkenAppWindow* window;
@property (nonatomic, strong) HarkenAppOpenGLView* glView;
@property (nonatomic, strong) NSTimer* renderTimer;
@property (nonatomic, assign) BOOL shouldClose;
@end

@implementation HarkenAppDelegate

- (void)showStartupPages {
    const AppSettings& settings = _appState->settings;
    WKWebViewConfiguration* configuration = [[[WKWebViewConfiguration alloc] init] autorelease];
    configuration.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    _loadingWebView = [[WKWebView alloc] initWithFrame:self.glView.bounds configuration:configuration];
    _loadingWebView.navigationDelegate = self;
    _loadingWebView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    // Keep the shared page and its message protocol identical to WebView2.
    WKWebViewConfiguration* welcomeConfiguration = [[configuration copy] autorelease];
    WKUserContentController* userContent = [[[WKUserContentController alloc] init] autorelease];
    welcomeConfiguration.userContentController = userContent;
    WKUserScript* welcomePaint = [[[WKUserScript alloc]
        initWithSource:@R"JS(
            requestAnimationFrame(() => requestAnimationFrame(() => {
                window.webkit.messageHandlers.startup.postMessage("welcome_ready");
            }));
        )JS" injectionTime:WKUserScriptInjectionTimeAtDocumentEnd forMainFrameOnly:YES] autorelease];
    [userContent addUserScript:welcomePaint];
    WKUserScript* bridge = [[[WKUserScript alloc]
        initWithSource:@"window.chrome = { webview: window.webkit.messageHandlers.startup };"
        injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES] autorelease];
    [userContent addUserScript:bridge];
    [userContent addScriptMessageHandler:self name:@"startup"];
    _welcomeWebView = [[WKWebView alloc] initWithFrame:self.glView.bounds configuration:welcomeConfiguration];
    _welcomeWebView.navigationDelegate = self;
    _welcomeWebView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    const ImVec4 color = kWelcomeBackgroundColor.Resolve(ThemeColors::current());
    NSColor* background = [NSColor colorWithSRGBRed:color.x green:color.y blue:color.z alpha:1.0];
    if (@available(macOS 12.0, *)) {
        _loadingWebView.underPageBackgroundColor = background;
        _welcomeWebView.underPageBackgroundColor = background;
    }
    [self.glView addSubview:_loadingWebView];
    [self.glView addSubview:_welcomeWebView];

    // WebKit initially paints its default white document. Keep the theme
    // visible while the real page reaches its first paint.
    _startupWindowBackground = [self.window.backgroundColor retain];
    self.window.backgroundColor = background;
    _startupBackdrop = [[NSView alloc] initWithFrame:self.glView.bounds];
    _startupBackdrop.wantsLayer = YES;
    _startupBackdrop.layer.backgroundColor = background.CGColor;
    _startupBackdrop.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [self.glView addSubview:_startupBackdrop];

    // Preload under the welcome page so the handoff never exposes a blank view.
    [_welcomeWebView loadHTMLString:StartupWebString(BuildFlashUiWelcomeHtml(settings, settings.userName))
                            baseURL:nil];
    [_loadingWebView loadHTMLString:StartupWebString(BuildFlashUiLoadingHtml(settings)) baseURL:nil];
}

- (void)dismissStartupBackdrop {
    if (!_startupBackdrop) return;
    self.window.backgroundColor = _startupWindowBackground;
    [_startupWindowBackground release];
    _startupWindowBackground = nil;
    [_startupBackdrop removeFromSuperview];
    [_startupBackdrop release];
    _startupBackdrop = nil;
}

- (void)dismissWelcomePage {
    [self dismissStartupBackdrop];
    if (!_welcomeWebView) return;
    [_welcomeWebView.configuration.userContentController removeScriptMessageHandlerForName:@"startup"];
    _welcomeWebView.navigationDelegate = nil;
    [_welcomeWebView removeFromSuperview];
    [_welcomeWebView release];
    _welcomeWebView = nil;
}

- (void)dismissStartupPages {
    [self dismissWelcomePage];
    _loadingWebView.navigationDelegate = nil;
    [_loadingWebView removeFromSuperview];
    [_loadingWebView release];
    _loadingWebView = nil;
}

- (void)userContentController:(WKUserContentController*)controller
      didReceiveScriptMessage:(WKScriptMessage*)message {
    if (message.webView != _welcomeWebView || !message.frameInfo.isMainFrame ||
        ![message.body isKindOfClass:[NSString class]]) return;
    if ([message.body isEqualToString:@"welcome_ready"]) {
        [self dismissStartupBackdrop];
        if (self.window.isKeyWindow) [self.window makeFirstResponder:_welcomeWebView];
    } else if ([message.body isEqualToString:@"welcome_continue"]) {
        _welcomeContinued = YES;
    }
}

- (void)webView:(WKWebView*)webView decidePolicyForNavigationAction:(WKNavigationAction*)action
    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    const BOOL isStartupPage = [action.request.URL.absoluteString isEqualToString:@"about:blank"];
    decisionHandler(isStartupPage ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
    if (webView == _loadingWebView) _loadingPageReady = YES;
}

- (void)startupPageFailed:(NSError*)error {
    NSLog(@"Harken Search startup page failed: %@", error.localizedDescription);
    [self dismissStartupPages];
    if (_reopenLibrary && !_startup.active()) {
        _startup.start();
        _reportedStartupPhase = -1;
    }
}

- (void)webView:(WKWebView*)webView didFailProvisionalNavigation:(WKNavigation*)navigation
      withError:(NSError*)error {
    [self startupPageFailed:error];
}

- (void)webView:(WKWebView*)webView didFailNavigation:(WKNavigation*)navigation
      withError:(NSError*)error {
    [self startupPageFailed:error];
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView*)webView {
    [self startupPageFailed:[NSError errorWithDomain:WKErrorDomain
                                             code:WKErrorWebContentProcessTerminated userInfo:nil]];
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    // Gate startup before creating a product window, opening a library or
    // starting audio. Finder's working directory is not the app bundle.
    const auto layout = Platform::HarkenUserData::EnsureLayout();
    const auto settingsDir = Platform::HarkenUserData::WideToUtf8Path(layout.activeSettingsDir);
    g_appSettingsPathUtf8 = Platform::HarkenUserData::JoinExeFileUtf8(settingsDir, "settings.ini");
    // Use the saved interface language before AppState exists. As in the
    // installer, non-Chinese readers use the packaged English legal text.
    if (!settingsDir.empty()) {
        const auto settings = LoadKeyValueFile(g_appSettingsPathUtf8);
        const auto it = settings.find("language");
        if (it != settings.end()) {
            const int language = ParseInt(it->second, 0);
            if (language >= 0 && language <= static_cast<int>(AppLanguage::Japanese)) {
                g_currentLanguage = static_cast<AppLanguage>(language);
            }
        }
    }
    const auto documentLanguage = g_currentLanguage == AppLanguage::Chinese
        ? aris::legal::LegalDocumentLanguage::Chinese : aris::legal::LegalDocumentLanguage::English;
    const auto consent = settingsDir.empty() ? aris::legal::ConsentResult::TechnicalFailure
        : aris::legal::EnsureRequiredConsent(nullptr, g_appSettingsPathUtf8,
              SOUNDMANAGER_VERSION_STRING, Platform::GetExeDir() + "/docs/legal",
              nullptr, Platform::MacOS::ReadConsentDocument, documentLanguage);
    if (consent != aris::legal::ConsentResult::Accepted) {
        if (consent == aris::legal::ConsentResult::TechnicalFailure) {
            NSAlert* alert = [[[NSAlert alloc] init] autorelease];
            alert.messageText = [NSString stringWithUTF8String:L(Consent_Title)];
            alert.informativeText = [NSString stringWithUTF8String:L(Consent_Unavailable)];
            [alert runModal];
        }
        [NSApp terminate:nil];
        return;
    }

    const NSRect frame = NSMakeRect(0, 0, 1180, 760);
    const NSUInteger styleMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                 NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    self.window = [[HarkenAppWindow alloc] initWithContentRect:frame
                                              styleMask:styleMask
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    [self.window setTitle:@"Harken Search"];
    [self.window setContentMinSize:NSMakeSize(880, 560)];
    // ImGui writes sRGB values into the OpenGL framebuffer. Without a declared
    // colour space the window server hands those numbers to a wide-gamut
    // display as if they were already display-native, which oversaturates every
    // saturated colour (the theme's greens and blues came out visibly hotter
    // than the Windows build's). Declaring sRGB makes the compositor convert
    // instead of reinterpret, so a colour token lands on screen at the value
    // the theme set.
    [self.window setColorSpace:[NSColorSpace sRGBColorSpace]];
    [self.window center];
    [self.window setDelegate:self];
    [self.window setReleasedWhenClosed:NO];
    [self.window registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    // The ImGui macOS backend updates the pointer position only from
    // mouse-moved events, and AppKit delivers those only when the window asks
    // for them. Without this the UI renders but every click lands nowhere
    // because ImGui still thinks the cursor is at -FLT_MAX.
    [self.window setAcceptsMouseMovedEvents:YES];

    NSOpenGLPixelFormatAttribute attributes[] = {
        NSOpenGLPFADoubleBuffer,
        NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core,
        NSOpenGLPFAColorSize, 24,
        NSOpenGLPFAAlphaSize, 8,
        NSOpenGLPFADepthSize, 24,
        NSOpenGLPFAStencilSize, 8,
        NSOpenGLPFAAccelerated,
        0
    };
    NSOpenGLPixelFormat* pixelFormat = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    if (!pixelFormat) {
        NSLog(@"Harken Search: no accelerated OpenGL pixel format available");
        [NSApp terminate:nil];
        return;
    }

    self.glView = [[HarkenAppOpenGLView alloc] initWithFrame:frame pixelFormat:pixelFormat];
    [self.window setContentView:self.glView];
    [[self.glView openGLContext] makeCurrentContext];

    g_imguiIniPathUtf8 = Platform::HarkenUserData::JoinExeFileUtf8(settingsDir, "imgui.ini");

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_ViewportsEnable;
    io.IniFilename = g_imguiIniPathUtf8.c_str();
    // Startup baseline exactly as the Windows host sets it up at ImGui init:
    // ImGui's own dark defaults first, then the product's Dark scheme. The
    // settings-driven theme replaces it once settings are loaded, below.
    ImGui::StyleColorsDark();
    ApplyTheme(AppTheme::Dark);

    // Baseline fonts before any backend that may measure text.
    LoadChineseFont(io, static_cast<float>(kChromeFontPx),
                    static_cast<float>(kDefaultReadingFontPx),
                    static_cast<float>(kDefaultListFontPx));

    ImGui_ImplOSX_Init(self.glView);
    Platform::MacViewports::InstallViewportCallbacks();
    ImGui_ImplOpenGL3_Init("#version 150");

    _appState = std::make_unique<AppState>();
    g_appState = _appState.get();
    _appState->panelSimilarSounds.visible = false;
    LoadAudioSettingsEarly(*_appState);
    if (!_appState->audioEngine.initialize(_appState->settings.audioPeriodSizeMs)) {
        AppendDiagLogLine(L"STARTUP: audioEngine.initialize failed; continuing without playback");
    }
    LoadAppSettings(*_appState);
    StartDesktopMusicAnalysis(_appState->musicAnalyzer);
    AIEngineConfig aiConfig;
    aiConfig.modelPath = GetDefaultModelDir();
    aiConfig.modelName = _appState->aiModelName;
    aiConfig.useGpu = false; // Accelerate CPU build, no Metal dependency.
    aiConfig.defaultLanguage = "zh";
    const auto tempRoot = Platform::FileSystem::TemporaryDirectory();
    aiConfig.tempDir = (tempRoot.empty() ? aiConfig.modelPath : tempRoot) + "/HarkenSearch-AI";
    _appState->aiEngineInitialized.store(GetAIEngine().Initialize(aiConfig));
    _appState->aiModelLoaded.store(GetAIEngine().IsModelLoaded());
    // Theme: the same startup sequence the Windows host runs. Settings are the
    // only input; the palette, ImGui style colors and waveform colors all come
    // from ThemeColors through the shared ApplyThemeForSettings entry.
    harken::theme_schedule::Initialize(g_appSettingsPathUtf8);
    harken::theme_schedule::Tick(*_appState, true);
    UpdateImGuiUiScaleSchemeB(*_appState, MainWindowUiDpiScale());
    _reopenLibrary = !_appState->currentDbPathUtf8.empty() &&
        PathExistsUtf8(_appState->currentDbPathUtf8);
    [self showStartupPages];

    Platform::Shim::RegisterMainWindow((__bridge void*)self.window);
    ApplyShowManagerGlobalHotkey(_appState->settings);
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    self.shouldClose = NO;

    _swapInterval = 1;
    [self scheduleFrames:1.0 / 60.0];
}

- (void)scheduleFrames:(NSTimeInterval)interval {
    if (self.renderTimer && self.renderTimer.timeInterval == interval) return;
    [self.renderTimer invalidate];
    self.renderTimer = [NSTimer scheduledTimerWithTimeInterval:interval
                                                       target:self
                                                     selector:@selector(renderFrame)
                                                     userInfo:nil
                                                      repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:self.renderTimer forMode:NSEventTrackingRunLoopMode];
}

- (void)wakeFrames {
    if (!_appState || !self.renderTimer || self.shouldClose) return;
    _appState->lastInputTime = std::chrono::steady_clock::now();
    [self.renderTimer setFireDate:[NSDate date]];
}

- (void)windowDidDeminiaturize:(NSNotification*)notification {
    [self wakeFrames];
}

- (void)windowDidChangeOcclusionState:(NSNotification*)notification {
    if (self.window.occlusionState & NSWindowOcclusionStateVisible) [self wakeFrames];
}

- (void)advanceStartupAfterPresent {
    AppState& state = *_appState;
    const auto now = StartupProgress::Clock::now();
    const bool probe = std::getenv("HARKEN_STARTUP_PROGRESS_PROBE") != nullptr;
    if (probe && _reportedStartupPhase != _startup.completed()) {
        _reportedStartupPhase = _startup.completed();
        std::fprintf(stderr, "[startup] presented %d/%d frame=%d covers=%zu\n",
                     _reportedStartupPhase, StartupProgress::total,
                     ImGui::GetFrameCount(), _startupCovers.size());
        std::fflush(stderr);
    }
    switch (_startup.phase()) {
        case StartupPhase::OpenDatabase:
            _startup.presented(now);
            if (!_reopenLibrary) {
                _startup.advance();
                break;
            }
            AppendDiagLogF(L"STARTUP: reopening library %hs", state.currentDbPathUtf8.c_str());
            if (BeginStartupDatabaseSwitch(state, state.currentDbPathUtf8))
                _startup.advance();
            else
                _startup.cancel();
            break;
        case StartupPhase::WaitForDatabase:
            if (!_reopenLibrary) {
                _startup.advance();
                break;
            }
            PumpDatabaseSwitchIfPending(state);
            if (!state.dbSwitchInProgress) {
                if (state.dbSwitchJustCompleted && state.database.isOpen()) {
                    if (state.database.ucsIndexStartupState() == Database::UcsIndexStartupState::Pending)
                        _deferredUcsStartupGeneration = state.backfillDbGeneration;
                    _startup.advance();
                } else {
                    _startup.cancel();
                }
            }
            break;
        case StartupPhase::PrepareLibrary:
            _startup.advance();
            break;
        case StartupPhase::StartSearch:
            if (state.dbSwitchNeedsRefresh) {
                state.dbSwitchNeedsRefresh = false;
                UpdateDatabaseWindowTitle(self.window, state);
                RefreshSearchResults(state, true);
            }
            _startupDeadline = StartupProgress::Clock::now() + std::chrono::milliseconds(2800);
            _startup.advance();
            break;
        case StartupPhase::WaitForResults:
            (void)PumpOneAsyncSearchResult(state);
            if ((!state.pendingSearchRequestId && !state.pendingFacetRequestId &&
                 !state.asyncSearchInProgress) || now >= _startupDeadline)
                _startup.advance();
            break;
        case StartupPhase::PrepareCovers:
            _startupCovers = CollectStartupCovers(state);
            _startupDeadline = StartupProgress::Clock::now() + std::chrono::milliseconds(2800);
            _startup.advance();
            break;
        case StartupPhase::WarmCovers: {
            CoverModule::PumpCoverTextureUploads(8, 3000);
            size_t loaded = 0;
            size_t failed = 0;
            for (const auto& cover : _startupCovers) {
                CoverModule::TextureHandle texture;
                if (CoverModule::GetCoverTextureByKey(cover, texture) && texture.textureId)
                    ++loaded;
                else if (CoverModule::IsCoverKeyFailed(cover))
                    ++failed;
            }
            const bool timedOut = now >= _startupDeadline;
            if (_startup.finishWarmup(loaded + failed == _startupCovers.size(), timedOut)) {
                if (probe) {
                    std::fprintf(stderr, "[startup] covers total=%zu loaded=%zu failed=%zu timed_out=%d\n",
                                 _startupCovers.size(), loaded, failed, timedOut ? 1 : 0);
                    std::fflush(stderr);
                }
                _startupCovers.clear();
            }
            break;
        }
        case StartupPhase::Ready:
            _startup.presented(now);
            break;
        case StartupPhase::Inactive:
            break;
    }
}

- (void)renderFrame {
    if (pluginDrag) return;
    if (self.shouldClose || !_appState) return;
    if (_welcomeWebView) {
        if (_startupBackdrop || !_welcomeContinued || !_loadingPageReady) return;
        [self dismissWelcomePage];
        _startup.start();
        _reportedStartupPhase = -1;
        _webStartupPhase = -1;
    }
    const auto now = StartupProgress::Clock::now();
    if (!_startup.canRender(now)) return;
    const bool mainVisible = self.window.visible && !self.window.miniaturized && !NSApp.hidden &&
        (self.window.occlusionState & NSWindowOcclusionStateVisible);
    const bool visible = mainVisible || (!NSApp.hidden && Platform::MacViewports::HasVisibleWindow());
    const bool focused = visible && NSApp.active;
    const bool starting = _startup.active() || _loadingWebView;
    AppState& app = *_appState;
    const bool playing = app.audioEngine.isPlaying();
    const auto pacing = harken::frame::Decide(focused, visible, playing,
        app.scanCompletionPending.load(std::memory_order_acquire),
        harken::frame::HasPendingWork(app) || app.dbSwitchInProgress || self.window.finderDropHover,
        std::chrono::duration<double>(now - app.lastInputTime).count(),
        std::chrono::duration<double>(now - app.lastInteractTime).count());
    const int limit = app.settings.fpsLimit;
    int displayHz = 60;
    if (@available(macOS 12.0, *)) {
        if (!limit) displayHz = self.window.screen.maximumFramesPerSecond;
    }
    const double interval = harken::frame::TimerInterval(limit, displayHz,
        starting && visible ? 0 : pacing.delayMs);
    [self scheduleFrames:interval];
    static const bool probe = std::getenv("HARKEN_FRAME_PACING_PROBE") != nullptr;
    if (probe) {
        std::fprintf(stderr, "[pace] %.6f visible=%d active=%d mini=%d playing=%d limit=%d interval=%.6f\n",
            std::chrono::duration<double>(now.time_since_epoch()).count(), visible, focused,
            (int)self.window.miniaturized, playing, limit, interval);
    }
    if (starting && !visible) return;
    const GLint swap = harken::frame::SwapInterval(limit);
    if (swap != _swapInterval) {
        [[self.glView openGLContext] setValues:&swap forParameter:NSOpenGLContextParameterSwapInterval];
        _swapInterval = swap;
    }
    [[self.glView openGLContext] makeCurrentContext];

    const bool submitUI = visible || ImGui::GetPlatformIO().Viewports.Size > 1;
    if (_appState) {
        harken::theme_schedule::Tick(*_appState);
        if (submitUI && !_startup.active()) harken::settings::BeginAppearancePreview(*_appState);
        UpdateImGuiUiScaleSchemeB(*_appState, MainWindowUiDpiScale());
    }
    if (_appState) ProbeTheme(*_appState);

    ImGui_ImplOpenGL3_NewFrame();
    Platform::MacViewports::UpdateScreens();
    ImGui_ImplOSX_NewFrame(self.glView);
    ImGui::NewFrame();
    aura::ui::focus::UpdateFocusTracker();
    HarkenOsxFlushPendingText();

    if (std::getenv("HARKEN_UI_INPUT_PROBE")) ProbeInput(ImGui::GetIO());

    if (_startup.active()) {
        const int completed = _startup.completed();
        if (_loadingWebView && _webStartupPhase != completed) {
            _webStartupPhase = completed;
            const auto phase = _startup.phase();
            const auto script = BuildProgressScript(completed, StartupProgress::total,
                GetLocalizedString(StartupPhaseText(phase, !_startupCovers.empty())));
            [_loadingWebView evaluateJavaScript:StartupWebString(script)
                             completionHandler:^(id result, NSError* error) {
                if (!self->_loadingWebView) return;
                if (error) {
                    [self startupPageFailed:error];
                } else if (phase == StartupPhase::Ready) {
                    self->_finalProgressAt = StartupProgress::Clock::now();
                    self->_finalProgressApplied = YES;
                }
            }];
        }
    } else if (_appState) {
        AppState& state = *_appState;
        // Same completion order as the Windows frame loop: the deferred
        // refresh after a switch, a finished folder removal, the database
        // switch, then the random-audition pool built for the new results.
        if (state.dbSwitchNeedsRefresh) {
            state.dbSwitchNeedsRefresh = false;
            UpdateDatabaseWindowTitle(self.window, state);
            RefreshSearchResults(state, true);
        }
        PumpFolderSubtreeRemoval(state);
        PumpDatabaseSwitchIfPending(state);
        if (state.dbSwitchSettleFramesRemaining > 0) {
            --state.dbSwitchSettleFramesRemaining;
        }
        PumpInitRandomSamplingPoolIfPending(state);
        PumpFinderDropImport(state);

        if (state.needsDatabaseRefresh.load() && !state.dbSwitchInProgress &&
            !state.isScanning.load() && !ImGui::IsPopupOpen(L(Dlg_ScanFolder)) &&
            state.needsDatabaseRefresh.exchange(false)) {
            state.invalidateCoverWallAfterDatabaseContentChange();
            state.viewMode = ViewMode::Database;
            RefreshSearchResults(state, true);
        }

        const double watcherNow = ImGui::GetTime();
        if (!state.dbSwitchInProgress && !state.isScanning.load() &&
            state.database.ucsIndexStartupState() == Database::UcsIndexStartupState::Ready &&
            watcherNow - state.lastWatcherRefreshTime >= 1.0) {
            state.lastWatcherRefreshTime = watcherNow;
            state.database.refreshFileSystemWatcher();
        }

        if (state.audioEngine.pumpLoadFileIfPending()) {
            state.lastSelectionOrLoadTime = ImGui::GetTime();
            state.loadErrorToast.clear();
            state.loadErrorToastUntil = 0.0;
            OnAudioLoadPumped(state);
            state.audioEngine.playIfLoadReady();
            const auto playedFileId = state.currentFileId;
            aura::playback::MarkStartedPlaybackPlayed(
                state, state.audioEngine.isPlaying(),
                state.audioEngine.getLoadedFilePath(), playedFileId);
            if (aura::playback::RecordSuccessfulPlayStats(
                    state.database, _playStatsGate,
                    {true, state.audioEngine.isPlaying(), playedFileId, ++_playStatsLoadToken})) {
                const auto updateCachedCount = [playedFileId](std::vector<AudioRecord>& rows) {
                    for (auto& record : rows) {
                        if (record.id == playedFileId && record.playCount < (std::numeric_limits<int>::max)()) {
                            ++record.playCount;
                        }
                    }
                };
                updateCachedCount(state.searchResults);
                updateCachedCount(state.albumGrid.expandedTracks);
                for (auto& tab : state.listTabs) {
                    if (tab.searchResultsSnapshotValid) updateCachedCount(tab.searchResults);
                }
            }
        } else {
            aura::ui::PumpAudioLoadFailure(state);
        }

        // Keep completion pumps, playback transitions and dirty settings alive
        // even while the drawable is hidden.
        // UpdatePlatformWindows retires windows omitted from a frame. Keep
        // existing panels submitted at the hidden cadence so uncovering only
        // a panel can wake rendering. EndFrame below skips all presentation.
        if (submitUI) {
            RenderUI(state);
            harken::settings::EndAppearancePreview(state);
            GuardInfoMetadataContext(state);
            RenderInfoMetadataLeavePrompt(state);
        } else {
            PumpHiddenFrame(state);
        }
        FlushSettingsDirty(state);
        ProcessPendingProductModeToggle(state);
        UpdateContinuousPlayback(state);
        const bool pluginImport = ConsumePluginLibraryChange();
        if (state.reaperImportTitlePending) {
            state.reaperImportTitlePending = false;
            UpdateDatabaseWindowTitle(self.window, state);
        } else if (pluginImport) {
            UpdateDatabaseWindowTitle(self.window, state);
        }
    }

    if (!visible) {
        ImGui::EndFrame();
    } else {
        if (self.window.finderDropHover) {
            const ImGuiViewport* viewport = ImGui::GetMainViewport();
            const float inset = 3.0f;
            ImGui::GetForegroundDrawList()->AddRect(
                ImVec2(viewport->Pos.x + inset, viewport->Pos.y + inset),
                ImVec2(viewport->Pos.x + viewport->Size.x - inset,
                       viewport->Pos.y + viewport->Size.y - inset),
                ImGui::GetColorU32(ImGuiCol_DragDropTarget), 0.0f, 0, 3.0f);
        }

        ImGui::Render();

        const NSRect bounds = [self.glView bounds];
        const int width = static_cast<int>(bounds.size.width);
        const int height = static_cast<int>(bounds.size.height);
        glViewport(0, 0, width, height);
        const ImVec4 clear = GetThemeClearColor();
        glClearColor(clear.x, clear.y, clear.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }
    // Update even after EndFrame: the platform backend must retire old windows
    // before the next NewFrame, including frames with an occluded main window.
    ImGui::UpdatePlatformWindows();
    if (visible) ImGui::RenderPlatformWindowsDefault();
    [[self.glView openGLContext] makeCurrentContext];
    // Both paths have finished using the old textures, and GL is still current.
    FlushDeferredMiniWaveTextureDeletes();
    if (mainVisible) {
        [[self.glView openGLContext] flushBuffer];
        if (_startup.active()) {
            // The shared progress bar animates for 280 ms. The native Ready
            // phase also holds the loading page for 200 ms after presentation.
            if (_startup.phase() == StartupPhase::Ready && _loadingWebView &&
                (!_finalProgressApplied || now - _finalProgressAt < std::chrono::milliseconds(120))) return;
            [self advanceStartupAfterPresent];
        } else if (_loadingWebView) {
            // The first ImGui frame is already in the drawable when WebKit leaves.
            [self dismissStartupPages];
            [self makeImGuiTextResponderFirstResponder];
        }
        if (probe) {
            const auto presented = std::chrono::steady_clock::now();
            std::fprintf(stderr, "[present] %d %.6f zoom=%.3f center=%.6f spectrum=%d\n",
                ImGui::GetFrameCount(), std::chrono::duration<double>(presented.time_since_epoch()).count(),
                app.waveformDisplayZoom, app.waveformDisplayViewCenter, app.spectrogramTexture != 0);
        }
    }
    if (_appState && !_startup.active() && _deferredUcsStartupGeneration != 0 &&
        !_appState->dbSwitchInProgress) {
        AppState& state = *_appState;
        if (_deferredUcsStartupGeneration != state.backfillDbGeneration || !state.database.isOpen()) {
            _deferredUcsStartupGeneration = 0;
        } else {
            const auto repair = state.database.ucsIndexStartupState();
            if (repair == Database::UcsIndexStartupState::Pending) {
                state.database.startDeferredUcsIndexRepair();
            } else {
                _deferredUcsStartupGeneration = 0;
                if (repair == Database::UcsIndexStartupState::Ready) {
                    const bool writable = sqlite3_db_readonly(state.database.db(), "main") == 0;
                    if (writable) {
                        state.backfillQueue.rebuildFromDatabase(&state.database, 4096);
                        aura::GlobalBackfillWorkerPool().start(
                            state.currentDbPathUtf8, state.backfillDbGeneration,
                            &state.backfillQueue, aura::RecommendedBackfillWorkerThreads());
                    }
                    if (state.settings.autoReconcileOnStartup)
                        state.database.enqueueStartupReconciliation();
                }
                if (state.ucsStartupSearchDeferred) RefreshSearchResults(state, true);
            }
        }
    }
}

// ImGui's macOS backend receives typed characters through the text-input
// responder it installs as a subview of the view we hand it. AppKit only routes
// key events to the first responder, and becoming key resets that, so put the
// responder back whenever the window becomes key.
- (void)makeImGuiTextResponderFirstResponder {
    for (NSView* subview in self.glView.subviews) {
        if ([subview respondsToSelector:@selector(insertText:replacementRange:)]) {
            [self.window makeFirstResponder:subview];
            return;
        }
    }
}

- (void)windowDidBecomeKey:(NSNotification*)notification {
    [self wakeFrames];
    if (_welcomeWebView) {
        [self.window makeFirstResponder:_welcomeWebView];
    } else if (!_loadingWebView) {
        [self makeImGuiTextResponderFirstResponder];
    }
}

- (BOOL)windowShouldClose:(NSWindow*)sender {
    [NSApp terminate:nil];
    return NO; // Keep the window alive if a plugin asks the user to decide.
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender {
    if (pluginDrag) return NSTerminateCancel;
    if (_appState && HoldExitForPlugins()) {
        [NSApp unhide:nil];
        if (self.window.miniaturized) [self.window deminiaturize:nil];
        [self.window makeKeyAndOrderFront:nil];
        [self wakeFrames];
        return NSTerminateCancel;
    }
    self.shouldClose = YES;
    return NSTerminateNow;
}

- (void)applicationWillTerminate:(NSNotification*)notification {
    if (!_appState) return;  // Consent ended before ImGui and the backends started.
    [[self.glView openGLContext] makeCurrentContext];
    ShutdownMacPlugins();
    Platform::MacHotkey::Reset();
    Platform::Shim::RegisterMainWindow(nullptr);
    [self.renderTimer invalidate];
    self.renderTimer = nil;
    ShutdownAIEngine();
    g_finderDropImport.stopRequested.store(true);
    if (g_finderDropImport.result.valid()) g_finderDropImport.result.wait();
    [self dismissStartupPages];
    if (_appState && _appState->settingsDirty) {
        SaveAppSettings(*_appState);
    }
    [[self.glView openGLContext] makeCurrentContext];
    if (_appState) {
        WaitForDatabaseSwitchThread();
        _appState->musicAnalyzer.stop();
        _appState->waveformWorker.stop();
        _appState->searchWorker.stop();
        _appState->requestCancelScanTask();
        if (_appState->scanThread.joinable()) {
            _appState->scanThread.join();
        }
        _appState->joinRetiredScanThreads();
        // The project sender still owns AppState feedback until the host acknowledges the batch.
        if (_appState->dawSendThread.joinable()) _appState->dawSendThread.join();
        aura::ui::ShutdownRelinkWorkflow(*_appState);
        aura::GlobalBackfillWorkerPool().stop();
        _appState->database.stopFileSystemWatcher();
    }
    [[self.glView openGLContext] makeCurrentContext];
    CoverModule::ShutdownCoverWallPrecache();
    if (_appState) {
        // Windows exit order: jobs holding the library connection finish
        // before it closes, the cover-key cache flushes after the last
        // writer, and audio stops before the caches are released.
        _appState->backfillQueue.onDbClosing(_appState->backfillDbGeneration);
        _appState->folderRemoval.Wait();
        _appState->metadataBatch.RequestCancel();
        _appState->metadataBatch.Join();
        _appState->database.close();
        aura::cover_cache::FlushPersistence();
        _appState->audioEngine.shutdown();
    }
    @autoreleasepool { ImGui::DestroyPlatformWindows(); }
    Platform::MacViewports::TraceShutdown();
    [[self.glView openGLContext] makeCurrentContext];
    ReleaseSpectrogramUploadBuffers();
    CoverModule::ClearAllCoverCaches();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplOSX_Shutdown();
    ImGui::DestroyContext();
    g_appState = nullptr;
    _appState.reset();
    Platform::SetDiskIdlePrevention(false);
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    return self.window != nil;  // The first reader closes before the second opens.
}

@end

int main(int argc, const char* argv[]) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];

        HarkenAppDelegate* delegate = [[HarkenAppDelegate alloc] init];
        [app setDelegate:delegate];
        [app run];
    }
    return 0;
}

#endif  // __APPLE__
