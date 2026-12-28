#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef AURA_SOURCE_DIR
#define AURA_SOURCE_DIR "."
#endif

namespace {
std::string ReadText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::cerr << "Failed to open " << path.string() << "\n";
        std::exit(2);
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void RequireContains(const std::string& text, const std::string& needle, const char* label) {
    if (text.find(needle) == std::string::npos) {
        std::cerr << "Missing " << label << ": " << needle << "\n";
        std::exit(1);
    }
}

std::string SliceAfter(const std::string& text, const std::string& marker, size_t length) {
    const size_t pos = text.find(marker);
    if (pos == std::string::npos) return {};
    return text.substr(pos, std::min(length, text.size() - pos));
}

std::string TrimLeft(std::string_view line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    return std::string(line.substr(i));
}

bool ConditionMentions(const std::string& condition, const char* token) {
    return condition.find(token) != std::string::npos;
}

void RequireCleanupDrainUnconditional(const std::string& source, const char* cleanupMarker,
                                      const std::vector<std::string>& requiredCalls) {
    const size_t cleanupPos = source.find(cleanupMarker);
    if (cleanupPos == std::string::npos) {
        std::cerr << "Missing cleanup marker: " << cleanupMarker << "\n";
        std::exit(1);
    }

    std::vector<bool> found(requiredCalls.size());

    std::vector<std::string> stack;
    size_t lineStart = 0;
    bool inCleanup = false;
    int lineNo = 1;
    auto failWrapped = [&](const std::string& call, const std::string& cond) {
        std::cerr << "Cleanup drain is wrapped by preprocessor condition at line " << lineNo
                  << ": " << call << " inside " << cond << "\n";
        std::exit(1);
    };

    while (lineStart < source.size()) {
        size_t lineEnd = source.find('\n', lineStart);
        if (lineEnd == std::string::npos) lineEnd = source.size();
        const std::string line = source.substr(lineStart, lineEnd - lineStart);
        if (lineStart <= cleanupPos && cleanupPos < lineEnd) {
            inCleanup = true;
        }

        const std::string trimmed = TrimLeft(line);
        if (trimmed.rfind("#if", 0) == 0 || trimmed.rfind("#ifdef", 0) == 0 ||
            trimmed.rfind("#ifndef", 0) == 0) {
            stack.push_back(trimmed);
        } else if (trimmed.rfind("#elif", 0) == 0) {
            if (!stack.empty()) stack.back() = trimmed;
        } else if (trimmed.rfind("#else", 0) == 0) {
            if (!stack.empty()) stack.back() += " | #else";
        } else if (trimmed.rfind("#endif", 0) == 0) {
            if (!stack.empty()) stack.pop_back();
        }

        if (inCleanup) {
            for (std::size_t i = 0; i < requiredCalls.size(); ++i) {
                if (line.find(requiredCalls[i]) == std::string::npos) continue;
                found[i] = true;
                for (const auto& cond : stack) {
                    if (ConditionMentions(cond, "AURA_BUILD_DIAGNOSTICS") ||
                        ConditionMentions(cond, "AURA_INTERNAL_BETA") ||
                        ConditionMentions(cond, "SM_HAS_WEBVIEW2")) {
                        failWrapped(requiredCalls[i], cond);
                    }
                }
            }
        }

        if (lineEnd == source.size()) break;
        lineStart = lineEnd + 1;
        ++lineNo;
    }

    for (std::size_t i = 0; i < requiredCalls.size(); ++i) {
        if (!found[i]) {
            std::cerr << "Missing unconditional Cleanup drain: " << requiredCalls[i] << "\n";
            std::exit(1);
        }
    }
}

void RequireWaveformStopWakesIdleWorkers(const std::string& asyncWorker) {
    const auto stopStart = asyncWorker.find("void WaveformWorker::stop() {");
    const auto stopEnd = asyncWorker.find("\n}", stopStart);
    if (stopEnd == std::string::npos) {
        std::cerr << "Missing WaveformWorker::stop definition\n";
        std::exit(1);
    }
    const auto stop = std::string_view(asyncWorker).substr(stopStart, stopEnd - stopStart);
    const size_t lock = stop.find("std::lock_guard<std::mutex> lk(m_requestMutex);");
    const size_t publish = stop.find("m_running.store(false");
    const size_t unlock = stop.find("\n    }", lock);
    const size_t notify = stop.find("m_requestCv.notify_all();");
    const size_t join = stop.find("t.join()");
    if (!(lock < publish && publish < unlock && unlock < notify &&
          notify < join && join != std::string::npos)) {
        std::cerr << "Waveform shutdown must publish stop under the request mutex "
                     "before notifying and joining the idle workers\n";
        std::exit(1);
    }
}

void RequireMacScanShutdownBeforeStateReset(const std::string& macHost,
                                            const std::string& frameLoop) {
    const auto shutdown = macHost.find("- (void)applicationWillTerminate:");
    const auto stopTimer = macHost.find("[self.renderTimer invalidate];", shutdown);
    const auto drain = macHost.find("harken::frame::ShutdownBackgroundWork(", stopTimer);
    const auto close = macHost.find("harken::frame::ShutdownLibraryAndAudio(", drain);
    const auto destroy = macHost.find("_appState.reset();", close);
    // Refresh can be published before a scan or REAPER import finishes
    // writing to AppState. The handle must survive until retirement or exit.
    if (frameLoop.find("scanThread.detach(") != std::string::npos) {
        std::cerr << "Database refresh must not detach a scan or REAPER import thread\n";
        std::exit(1);
    }
    const auto background = frameLoop.find("void ShutdownBackgroundWork(");
    const auto waitForSwitch = frameLoop.find("WaitForDatabaseSwitchThread();", background);
    const auto cancelScan = frameLoop.find("state.requestCancelScanTask();", waitForSwitch);
    const auto joinScan = frameLoop.find("state.scanThread.join();", cancelScan);
    const auto joinRetired = frameLoop.find("state.joinRetiredScanThreads();", joinScan);
    const auto stopBackfill = frameLoop.find("aura::GlobalBackfillWorkerPool().stop();", joinRetired);
    if (!(shutdown < stopTimer && stopTimer < drain && drain < close && close < destroy &&
          destroy != std::string::npos && background < waitForSwitch &&
          waitForSwitch < cancelScan && cancelScan < joinScan && joinScan < joinRetired &&
          joinRetired < stopBackfill && stopBackfill != std::string::npos)) {
        std::cerr << "macOS must cancel and join the active and retired scans before "
                     "stopping backfill or releasing application state\n";
        std::exit(1);
    }
}
} // namespace

int main() {
    const std::filesystem::path root = AURA_SOURCE_DIR;
    const std::string windowsMain = ReadText(root / "src" / "WindowsMain.cpp");
    const std::string windowsHeader = ReadText(root / "src" / "WindowsMain.h");
    const std::string mainCpp = ReadText(root / "src" / "main.cpp");
    const std::string frameLoop = ReadText(root / "src" / "AppFrameLoop.cpp");
    const auto reaper = ReadText(root / "src" / "ReaperFileListImportWorkflow.cpp");
    const auto appState = ReadText(root / "src" / "AppState.h");
    RequireContains(appState, "retiredScanThreads.emplace_back(std::move(scanThread))",
                    "previous scan retained on replacement");
    for (const auto* source : { &mainCpp, &reaper }) {
        const auto start = source->find("state.beginNewScanTask(");
        const auto launch = source->find("state.scanThread = std::thread", start);
        if (launch == std::string::npos || source->find("scanThread.detach(") != std::string::npos) {
            std::cerr << "Scan and REAPER import must keep their thread owned by AppState\n";
            std::exit(1);
        }
    }

    RequireContains(windowsHeader,
                    "void RequestHarkenSearchExit(HWND hwnd, const wchar_t* reason);",
                    "exit helper declaration");
    RequireContains(windowsMain,
                    "std::atomic<bool> g_explicitExitRequested",
                    "explicit exit request state");
    RequireContains(windowsMain,
                    "void RequestHarkenSearchExit(HWND hwnd, const wchar_t* reason)",
                    "exit helper definition");

    const std::string helper = SliceAfter(windowsMain, "void RequestHarkenSearchExit(HWND hwnd, const wchar_t* reason)", 2200);
    RequireContains(helper, "g_explicitExitRequested.store(true", "exit helper marks explicit exit");
    RequireContains(helper, "kExitSettingsSaveAttempts", "exit helper bounds settings save retries");
    RequireContains(helper, "TrySaveAppSettings(*g_appState)", "exit helper attempts settings save before shutdown");
    RequireContains(helper, "RemoveTrayIconIfAny(hwnd);", "exit helper removes tray icon");
    RequireContains(helper, "DestroyWindow(hwnd);", "exit helper destroys window");
    RequireContains(helper, "PostQuitMessage(0);", "exit helper posts quit message");
    RequireContains(helper, "DIAG_SYSTEM(\"Shutdown\", \"ExitRequested\")", "exit helper diagnostic marker");

    const std::string trayBlock = SliceAfter(windowsMain, "if (cmd == TRAY_CMD_EXIT)", 240);
    RequireContains(trayBlock, "RequestHarkenSearchExit(hwnd, L\"tray-exit\")", "tray Exit uses unified exit helper");

    const std::string closeBlock = SliceAfter(windowsMain, "case WM_CLOSE:", 1500);
    RequireContains(closeBlock, "g_explicitExitRequested.load", "WM_CLOSE respects explicit exit flag");
    RequireContains(closeBlock, "RequestHarkenSearchExit(hwnd, L\"close-button-direct\")", "direct close action exits through helper");
    RequireContains(closeBlock, "MinimizeWindowNoAnimation(hwnd);", "minimize-to-tray preference remains available for close button only");

    const std::string splashBlock = SliceAfter(windowsMain, "static void RunBetaSplashScreen", 12000);
    RequireContains(splashBlock, "g_explicitExitRequested.load", "beta splash observes startup exit request");
    RequireContains(splashBlock, "StartupExitRequestedDuringSplash", "beta splash aborts before finalize");
    const std::string webUiLoading = SliceAfter(windowsMain, "static void RunWebView2LoadingScreen", 12000);
    RequireContains(webUiLoading, "g_explicitExitRequested.load", "web loading observes startup exit request");
    RequireContains(webUiLoading, "StartupExitRequestedDuringWebUiLoading", "web loading aborts before finalize");
    const std::string startupGate = SliceAfter(windowsMain, "if (!bypassStartupLoadingGate && useBetaSplashFallback)", 5000);
    RequireContains(startupGate, "StartupExitRequestedBeforeMainUi", "startup gate returns before main UI");

    // The audio waveform worker reads the library during shutdown.
    const auto libraryShutdown = frameLoop.find("void ShutdownLibraryAndAudio(");
    const auto libraryShutdownEnd = frameLoop.find("\n}", libraryShutdown);
    if (libraryShutdownEnd == std::string::npos) {
        std::cerr << "Missing shared library and audio shutdown definition\n";
        return 1;
    }
    const auto shutdownBody = std::string_view(frameLoop).substr(
        libraryShutdown, libraryShutdownEnd - libraryShutdown);
    const auto stopAudioWaveform = shutdownBody.find("state.audioEngine.stopWaveformWorker();");
    const auto closeDatabase = shutdownBody.find("state.database.close();");
    const auto shutdownAudio = shutdownBody.find("state.audioEngine.shutdown();");
    if (!(stopAudioWaveform < closeDatabase && closeDatabase < shutdownAudio &&
          shutdownAudio != std::string::npos)) {
        std::cerr << "Shared shutdown must stop audio waveform work before closing the database\n";
        return 1;
    }
    RequireContains(mainCpp, "RequestHarkenSearchExit(g_hwnd, L\"close-choice-exit\")", "close-choice Exit uses helper");
    RequireContains(mainCpp, "RequestHarkenSearchExit(g_hwnd, L\"file-menu-exit\")", "File Exit uses helper");

    RequireContains(windowsMain, "auto logShutdownStage = [](const char* stage)", "shutdown stage logger");
    RequireContains(windowsMain, "logShutdownStage(\"Begin\")", "shutdown begin marker");
    RequireContains(frameLoop, "trace(\"DawSendThreadJoinBegin\")", "DAW join begin marker");
    RequireContains(frameLoop, "trace(\"WaveformWorkerStopBegin\")", "waveform worker stop begin marker");
    RequireContains(frameLoop, "trace(\"DatabaseCloseBegin\")", "database close begin marker");
    RequireContains(frameLoop, "trace(\"AudioEngineShutdownBegin\")", "audio shutdown begin marker");
    RequireContains(windowsMain, "logShutdownStage(\"Complete\")", "shutdown complete marker");

    RequireCleanupDrainUnconditional(windowsMain, "    // Cleanup", {
        "harken::frame::ShutdownBackgroundWork(state, logShutdownStage);",
        "harken::frame::ShutdownLibraryAndAudio(state, logShutdownStage, stopQaScan);",
    });
    RequireCleanupDrainUnconditional(frameLoop, "void ShutdownBackgroundWork(", {
        "state.requestCancelScanTask();",
        "state.waveformWorker.stop();",
        "state.searchWorker.stop();",
        "aura::GlobalBackfillWorkerPool().stop();",
    });
    RequireCleanupDrainUnconditional(frameLoop, "void ShutdownLibraryAndAudio(", {
        "state.audioEngine.stopWaveformWorker();",
        "state.database.close();",
    });
    RequireWaveformStopWakesIdleWorkers(ReadText(root / "src" / "AsyncWorker.cpp"));
    RequireMacScanShutdownBeforeStateReset(ReadText(root / "src" / "platform" / "macos_app_host.mm"), frameLoop);

    std::cout << "Shutdown exit contract passed\n";
    return 0;
}
