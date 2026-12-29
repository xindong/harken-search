#pragma once

#include <string>

struct AppState;

namespace aura::ui {

// @stage7-contract
// Internal UI-thread orchestration boundary. Functions borrow AppState for the
// duration of the call and retain no new reference or external lifetime.
std::string WrapSimilarSoundsLabel(const char* text, float width);
void OpenSimilarSoundsWindow(AppState& state);
void InvalidateSimilarSoundsWindow(AppState& state);
void RenderSimilarSoundsContent(AppState& state, bool independentLayout = false);
void RenderSimilarSoundsWindow(AppState& state);
void ShowSimilarSoundsForAudit(AppState& state, bool docked);

} // namespace aura::ui
