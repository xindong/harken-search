#pragma once

#include <string>
#include <vector>

struct AppState;
struct AudioRecord;

namespace harken::clippackage {

inline constexpr char kBrowserAudioPathPayload[] = "HARKEN_BROWSER_AUDIO_PATHS";

// UI-thread only. Functions borrow AppState for the duration of the call and
// retain no reference to it.

// Shows the clip package track window through the shared function-window shell.
void OpenTrackWindow(AppState& state);
bool TrackWindowAvailable();
const char* TrackWindowTitle();

// Body of the track window. The workspace host supplies the shell, title,
// close control and padding; this draws no top-level window of its own.
void RenderTrackWindowContent(AppState& state);
int ReaperProjectSendTarget(const AppState& state);
void SendReaperProject(AppState& state, const std::string& path);

void DrawDraftContextItems(AppState& state, const std::vector<AudioRecord>& records);

// Opens the workbench with the given sounds as a new draft. Used by the Tools
// menu entry so picking sounds leads straight to arranging, not to a file save.
void OpenRecordsInWorkbench(AppState& state, const std::vector<AudioRecord>& records);
bool DraftOwnsShortcuts();

} // namespace harken::clippackage
