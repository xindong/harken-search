#pragma once

struct AppState;

namespace harken::clippackage {

// UI-thread only. Functions borrow AppState for the duration of the call and
// retain no reference to it.

// Tools menu entry that packs the selected sounds into one clip package: asks
// for the destination, then decodes and writes on a worker thread.
void DrawPackMenuItem(AppState& state);

// Reports a finished pack to the user. Call once per frame.
void PumpPack(AppState& state);

} // namespace harken::clippackage
