#pragma once

#include <vector>

struct AppState;
struct AudioRecord;

namespace harken::clippackage {

inline constexpr char kBrowserAudioPathPayload[] = "HARKEN_BROWSER_AUDIO_PATHS";

// UI-thread only. Functions borrow AppState for the duration of the call and
// retain no reference to it.

// Shows the clip package track window through the shared function-window shell.
void OpenTrackWindow(AppState& state);
void TickTrackWindowEdits(AppState& state);
// Tries to write the open package. Returns false when the write fails and the
// app must stay open; a second exit may leave if the package still cannot be written.
bool FlushOpenPackageBeforeExit(AppState& state);

// Body of the track window. The workspace host supplies the shell, title,
// close control and padding; this draws no top-level window of its own.
void RenderTrackWindowContent(AppState& state);

void DrawDraftContextItems(AppState& state, const std::vector<AudioRecord>& records);

// Opens the workbench with the given sounds as a new draft. Used by the Tools
// menu entry so picking sounds leads straight to arranging, not to a file save.
void OpenRecordsInWorkbench(AppState& state, const std::vector<AudioRecord>& records);
bool DraftOwnsShortcuts();

} // namespace harken::clippackage
