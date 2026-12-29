#pragma once

// The product's per-frame business steps, shared by both platform hosts.
//
// WinMain (src/WindowsMain.cpp) and the macOS host (src/platform/macos_app_host.mm)
// own the window, the message/event loop, the OpenGL context, the tray and the
// system hotkeys. Both hosts call these business steps in the order below.
//
// Frame order (host-only work in brackets):
//
//   PumpDeferredSearchAfterSwitch
//   PumpLibraryWork
//   PumpAudioLoad                  [host: report a load failure]
//   PumpAfterAudioLoad             [host: window title after a library switch]
//   PumpScanResults
//   ConsumeCoverRefreshSignals     [host: QA scan timing]
//   FinishCoverRefresh
//   BeginUiFrame
//   [host: RenderUI and the panels drawn with it]
//   RunBackgroundWorkAfterUi
//   ConsumeDatabaseWindowTitle     [host: apply the new native title, if any]

#include <optional>
#include <string>

struct AppState;
struct WaveformResult;
namespace aura { struct BackfillJob; }

namespace harken::frame {

// The search refresh deferred one frame after a library switch, so the
// synchronous query does not land on the switch frame. Runs before
// PumpLibraryWork so a refresh requested by frame N's switch pump is consumed
// on frame N+1.
void PumpDeferredSearchAfterSwitch(AppState& state);

// Finished folder removal, the asynchronous library switch, the random-audition
// pool for the new results, and the once-a-second library watcher refresh.
// ingestMode: the Windows ingest-only launch, which never watches the library.
void PumpLibraryWork(AppState& state, bool ingestMode);

// Completes a pending audio load before any UI depends on it: clears the old
// load error, schedules the main waveform detail, applies a jump requested on
// a mini waveform, starts playback and records the play. Returns true when a
// file finished loading this frame. When it returns false the host checks
// state.audioEngine.getLastLoadError() itself.
bool PumpAudioLoad(AppState& state);

// Main waveform detail requests (outside RenderUI so every UI mode follows the
// same path) and the leading-silence skip, which retries every frame until a
// waveform is available.
void PumpAfterAudioLoad(AppState& state);

// While scanning: incremental list refresh of newly committed rows (throttled).
// After a scan: rebuild the folder index, reload the sidebar, apply the
// scanned-path filter and requery the list.
void PumpScanResults(AppState& state);

// Poll only. The count is read off the UI thread, including for hidden frames.
std::optional<std::string> ConsumeDatabaseWindowTitle(AppState& state);

struct CoverRefreshSignals {
    bool postProcessCoverRefresh = false;  // post-scan maintenance finished
    bool backfillCoverRefresh = false;     // cover backfill wrote new covers
};

// Consumes the "covers changed" signals from post-scan maintenance and the
// cover backfill and invalidates the cover wall so clustering sees the new
// phash values.
CoverRefreshSignals ConsumeCoverRefreshSignals(AppState& state);

// Refreshes the scan-results cover view for the signals just consumed.
void FinishCoverRefresh(AppState& state, const CoverRefreshSignals& signals);

// Per-frame bookkeeping right before RenderUI: the visible-row set RenderUI
// fills, the three light warm-up frames after the main UI appears, and the
// library-switch settle countdown.
void BeginUiFrame(AppState& state);

// Optional instrumentation for the Windows cold-mini frame-budget probe.
struct WaveformFrameProbe {
    bool holdWorkerStart = false;
    bool ignorePlaying = false;
    bool* seedSubmitted = nullptr;
};

void RunBackgroundWorkAfterUi(AppState& state, WaveformFrameProbe probe = {});

// The Windows stacked-filter diagnostic explicitly warms the next result.
void EnqueueAudioDecoderPrewarmWindow(AppState& state, int anchorIndex, int lookahead);

bool MarkScanForegroundMiniTerminalForJob(AppState& state,
                                         const aura::BackfillJob& job,
                                         bool success, const std::string& reason);
bool StoreMiniWaveform(AppState& state, WaveformResult& result);
bool MergeWaveformMeterResult(AppState& state, WaveformResult& result);
void QueueWaveformMeterFollowup(AppState& state, const WaveformResult& result);

// The host may stop its own cover worker between these two steps.
using ShutdownTrace = void (*)(const char*);
void ShutdownBackgroundWork(AppState& state, ShutdownTrace trace);
void ShutdownLibraryAndAudio(AppState& state, ShutdownTrace trace,
                             void (*stopQaScan)() = nullptr);

}  // namespace harken::frame
