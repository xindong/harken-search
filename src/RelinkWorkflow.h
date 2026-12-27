#pragma once

struct AppState;
struct AudioRecord;

namespace aura::ui {

constexpr unsigned kRelinkShutdownJoinTimeoutMs = 10000;

// @stage7-contract
// API contract: all operations borrow AppState on the UI thread. Candidate
// workers preserve the existing publication order; the pump returns true
// when a committed change needs to refresh search results.
// Call after a non-successful audio pump. Idle frames leave pending loads intact.
void PumpAudioLoadFailure(AppState& state);
void EvaluateRelinkForRecord(AppState& state, const AudioRecord& record);
// Starts the batch scan. The window button and the isolated QA driver share
// this entry so both exercise the same code path.
void StartRelinkToolScan(AppState& state);
bool PumpRelinkWorkflow(AppState& state);
void ShutdownRelinkWorkflow(AppState& state);
bool RenderRelinkBanner(AppState& state);
// Batch relink body for the dock/floating host.
void RenderRelinkContent(AppState& state);
bool IsRelinkAudition(const AppState& state);
// Frame number in which the batch relink panel was last drawn. Zero until it
// has been drawn. Lets an isolated QA run prove the panel is really on screen.
unsigned RelinkToolRenderedFrame();

} // namespace aura::ui
