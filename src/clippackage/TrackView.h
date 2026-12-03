#pragma once

struct AppState;

namespace harken::clippackage {

// UI-thread only. Functions borrow AppState for the duration of the call and
// retain no reference to it.

// Shows the clip package track window through the shared function-window shell.
void OpenTrackWindow(AppState& state);

// Body of the track window. The workspace host supplies the shell, title,
// close control and padding; this draws no top-level window of its own.
void RenderTrackWindowContent(AppState& state);

} // namespace harken::clippackage
