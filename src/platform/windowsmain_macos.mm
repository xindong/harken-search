// macOS implementations of the shell services that src/main.cpp calls by the
// names declared in WindowsMain.h.
//
// WindowsMain.cpp owns these on Windows together with the Win32 message loop,
// the tray icon and the registry-backed default-player registration. macOS has
// no message loop and no registry, so each function here does one of two
// things, and says which in a comment:
//
//   - the real macOS behaviour (diagnostic log, sysinfo, click burst, cover
//     wall priority, minimise, global hotkey, quit), or
//   - no operation for features not provided here (tray icon, "set as
//     default player"). The UI still gets an
//     honest answer through the same return values Windows uses for "did not
//     work", so nothing claims success it did not get.

#include "WindowsMain.h"

#ifndef _WIN32

#include "AppState.h"
#include "DiagnosticFileLifecycle.h"
#include "platform/shim_window.h"
#include "platform/macos_global_hotkey.h"
#include "platform/system.h"

// AppKit's CarbonCore/Finder.h also declares a FolderInfo; AppState.h reaches
// Database.h, which uses that name, so rename the SDK one.
#define FolderInfo MacOSLegacyFolderInfo
#import <AppKit/AppKit.h>
#undef FolderInfo
#import <OpenGL/gl.h>

#include <sys/sysctl.h>
#include <sys/utsname.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// Defined in WindowsMain.cpp on Windows. RenderUI reads them; the macOS host
// writes them.
bool g_hideWindowOnDrag = true;
UINT g_hideWindowOnDragDelayMs = 400;
int g_suppressImGuiDragTooltipFrames = 0;
bool g_showManagerHotkeyRegisterOk = true;

bool startupEntryTransitionActive = false;
std::chrono::steady_clock::time_point startupEntryTransitionStart = std::chrono::steady_clock::now();
extern const float kStartupEntryTransitionMs = 760.0f;

namespace {

// Same object and same defaults Windows uses, so the settings toggle and the
// size readouts mean the same thing on both platforms.
HarkenSearch::DiagnosticFileLifecycle& DiagnosticFile() {
    static auto* file = [] {
        return new HarkenSearch::DiagnosticFileLifecycle(
            Platform::GetTempDirectory() + "HarkenSearch_diag.log", 10 * 1024 * 1024,
            sizeof(wchar_t));
    }();
    return *file;
}

std::atomic<std::uint64_t> g_lastUiLeftClickTickMs{0};
std::atomic<bool> g_coverWallPriorityMode{false};

std::string SysctlString(const char* name) {
    std::size_t size = 0;
    if (sysctlbyname(name, nullptr, &size, nullptr, 0) != 0 || size == 0) return {};
    std::string value(size, '\0');
    if (sysctlbyname(name, value.data(), &size, nullptr, 0) != 0) return {};
    while (!value.empty() && value.back() == '\0') value.pop_back();
    return value;
}

}  // namespace

// Diagnostic logging ------------------------------------------------------

void AppendDiagLogLine(const wchar_t* line) {
    if (!line) return;
    const std::wstring message(line);
    if (message.empty()) return;
    const std::uint64_t generation = DiagnosticFile().generation();
    std::thread([message, generation]() noexcept {
        auto& file = DiagnosticFile();
        if (!file.isEnabled()) return;
        file.appendAtGeneration(
            std::string_view(reinterpret_cast<const char*>(message.data()),
                             message.size() * sizeof(wchar_t)),
            generation);
    }).detach();
}

void AppendDiagLogF(const wchar_t* fmt, ...) {
    if (!fmt) return;
    wchar_t buffer[1024] = {};
    va_list args;
    va_start(args, fmt);
    vswprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), fmt, args);
    va_end(args);
    AppendDiagLogLine(buffer);
}

void SetDiagnosticFileEnabled(bool enabled) { DiagnosticFile().setEnabled(enabled); }

std::uint64_t GetDiagnosticFileSizeBytes() {
    return static_cast<std::uint64_t>(DiagnosticFile().sizeBytes());
}

std::uint64_t GetDiagnosticFileMaxBytes() {
    return static_cast<std::uint64_t>(DiagnosticFile().maxBytes());
}

bool ClearDiagnosticFile() { return DiagnosticFile().clear(); }

// System info -------------------------------------------------------------

std::string BuildSysInfo() {
    std::ostringstream info;
    const std::string productVersion = SysctlString("kern.osproductversion");
    const std::string build = SysctlString("kern.osversion");
    if (!productVersion.empty()) {
        info << "OS: macOS " << productVersion;
        if (!build.empty()) info << " (" << build << ")";
        info << "\n";
    }

    std::uint64_t memoryBytes = 0;
    std::size_t memorySize = sizeof(memoryBytes);
    if (sysctlbyname("hw.memsize", &memoryBytes, &memorySize, nullptr, 0) == 0) {
        info << "RAM: " << (memoryBytes / (1024 * 1024)) << " MB\n";
    }

    const std::string cpuName = SysctlString("machdep.cpu.brand_string");
    if (!cpuName.empty()) {
        info << "CPU: " << cpuName << "\n";
    } else {
        const std::string model = SysctlString("hw.model");
        if (!model.empty()) info << "CPU: " << model << "\n";
    }

    utsname systemInfo{};
    if (uname(&systemInfo) == 0) info << "Arch: " << systemInfo.machine << "\n";

    // Renderer string is only valid with a current GL context; the host makes
    // one current before the UI starts.
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    if (renderer) info << "GPU: " << renderer << "\n";

    info << "App: Harken Search Beta (built " << __DATE__ << " " << __TIME__ << ")\n";
    return info.str();
}

// UI interaction state ----------------------------------------------------

void MarkUiLeftClickNow() {
    g_lastUiLeftClickTickMs.store(Platform::MonotonicMilliseconds(), std::memory_order_relaxed);
}

bool IsRapidUiClickBurstActive() {
    const std::uint64_t lastTick = g_lastUiLeftClickTickMs.load(std::memory_order_relaxed);
    if (lastTick == 0) return false;
    const std::uint64_t now = Platform::MonotonicMilliseconds();
    return now >= lastTick && (now - lastTick) <= 320;
}

void SetCoverWallPriorityMode(bool enabled) {
    g_coverWallPriorityMode.store(enabled, std::memory_order_relaxed);
}

bool IsCoverWallPriorityMode() {
    return g_coverWallPriorityMode.load(std::memory_order_relaxed);
}

// Window management -------------------------------------------------------

void MinimizeWindowNoAnimation(HWND hwnd) {
    (void)hwnd;
    void* nsWindow = Platform::Shim::MainWindowNativeHandle();
    if (!nsWindow) return;
    NSWindow* window = (__bridge NSWindow*)nsWindow;
    // The Windows version suppresses the OS minimise animation. AppKit does not
    // expose that per window, so this is the standard miniaturise; the window
    // state itself does not depend on the animation.
    [window miniaturize:nil];
}

void MaybeShowTrayMinimizeHint(AppState& state, HWND hwnd) {
    (void)hwnd;
    // No status item exists on this platform yet, so there is no balloon to
    // attach. The flag is deliberately left false: the hint has not been shown,
    // and marking it shown would silence it for good if one is added later.
    (void)state;
}

void RequestHarkenSearchExit(HWND hwnd, const wchar_t* reason) {
    (void)hwnd;
    AppendDiagLogF(L"ExitRequested: reason=%s", reason ? reason : L"(unknown)");
    static constexpr int kExitSettingsSaveAttempts = 3;
    if (g_appState) {
        for (int attempt = 0; attempt < kExitSettingsSaveAttempts; ++attempt) {
            if (TrySaveAppSettings(*g_appState)) break;
            if (attempt + 1 < kExitSettingsSaveAttempts) Platform::SleepMilliseconds(50);
        }
    }
    [NSApp terminate:nil];
}

static void HandleShowManagerHotkeyToggle() {
    NSWindow* window = (__bridge NSWindow*)Platform::Shim::MainWindowNativeHandle();
    if (!window || NSApp.modalWindow || window.attachedSheet) return;
    if (NSApp.active && window.keyWindow && window.visible && !window.miniaturized) {
        [NSApp hide:nil];
        return;
    }
    if (NSApp.hidden) [NSApp unhide:nil];
    if (window.miniaturized) [window deminiaturize:nil];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

void ApplyShowManagerGlobalHotkey(const AppSettings& settings) {
    const auto& kb = settings.showManagerHotkey;
    g_showManagerHotkeyRegisterOk = Platform::MacHotkey::Register(
        settings.enableShowManagerHotkey ? kb.key : ImGuiKey_None,
        kb.ctrl, kb.shift, kb.alt, [] { HandleShowManagerHotkeyToggle(); });
}

void EnsureTrayIconAdded(HWND hwnd) {
    // No NSStatusItem is built for this platform yet. Windows keeps its tray
    // path; here there is nothing to add and nothing is reported as added.
    (void)hwnd;
}

// Default audio player registration ---------------------------------------

void SetAsDefaultPlayer() {
    // macOS has no per-app programmatic default-player registration; the user
    // does it in Finder's Get Info panel. Nothing is written here.
    AppendDiagLogLine(L"SetAsDefaultPlayer: not supported on macOS, no change made");
}

bool IsRegisteredAsDefault() {
    // Without a registered bundle association claim there is nothing to report
    // as default.
    return false;
}

#endif  // !_WIN32
