#pragma once

struct AppState;

namespace harken::clippackage {

// UI-thread only. Functions borrow AppState for the duration of the call and
// retain no reference to it.

// Tools menu entry that opens the workbench with the selected sounds as a new
// draft. Exporting the clip package happens from the workbench.
void DrawPackMenuItem(AppState& state);

} // namespace harken::clippackage
