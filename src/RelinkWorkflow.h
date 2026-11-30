#pragma once

struct AppState;
struct AudioRecord;

namespace aura::ui {

constexpr unsigned kRelinkShutdownJoinTimeoutMs = 10000;

// @stage7-contract
// API contract: all operations borrow AppState on the UI thread. Candidate
// workers preserve the existing publication order; render calls return true
// only when the composition root must refresh search results.
void EvaluateRelinkForRecord(AppState& state, const AudioRecord& record);
// Starts the maintenance panel's batch scan. The panel button and the isolated
// QA harness share this entry so both exercise the same code path.
void StartRelinkToolScan(AppState& state);
void PumpRelinkWorkflow(AppState& state);
void ShutdownRelinkWorkflow(AppState& state);
bool RenderRelinkBanner(AppState& state);
bool RenderRelinkTool(AppState& state);
// Frame number in which the batch relink panel was last drawn. Zero until it
// has been drawn. Lets an isolated QA run prove the panel is really on screen.
unsigned RelinkToolRenderedFrame();

} // namespace aura::ui
