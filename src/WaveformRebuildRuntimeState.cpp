#include "WaveformRebuildRuntimeState.h"

#include "AppState.h"

#include <utility>

namespace aura::waveform_rebuild {

void WaveformRebuildRuntimeState::Reset(
    AppState& state,
    bool cancelWorkerQueue) {
    state.waveformRebuildActive = false;
    state.waveformRebuildFullMode = false;
    state.waveformRebuildTotal = 0;
    state.waveformRebuildMiniTotal = 0;
    state.waveformRebuildDetailTotal = 0;
    state.waveformRebuildProgress = 0;
    state.waveformRebuildSkipped = 0;
    state.waveformRebuildFailed = 0;
    state.waveformRebuildFailures.clear();
    state.showWaveformRebuildFailureDetails = false;
    state.waveformRebuildCancel = false;
    state.waveformRebuildOffset = 0;
    state.waveformRebuildBatch.clear();
    state.waveformRebuildQueuedIds.clear();
    state.waveformRebuildBatchIdx = 0;
    state.waveformRebuildKnownBadIds.clear();
    state.waveformRebuildDeferred.clear();
    state.clearPendingWaveforms(cancelWorkerQueue);
    // Rows held back while the rebuild ran ask again now.
    state.waveformMiniCacheMiss.clear();
    state.waveformRebuildMiniOnlyMode = false;
    batchMiniOnly_ = false;
    incrementalMiniOnly_ = false;
}

void WaveformRebuildRuntimeState::RecordFailure(
    AppState& state, const WaveformResult& result) {
    if (!state.waveformRebuildActive || !state.waveformRebuildFullMode ||
        state.waveformRebuildCancel || !result.fullRebuild || result.success ||
        result.errorCode == "cancelled") {
        return;
    }
    ++state.waveformRebuildFailed;
    state.waveformRebuildFailures.emplace_back(result.filePath, result.errorCode);
}

void WaveformRebuildRuntimeState::Complete(AppState& state) {
    auto failures = std::move(state.waveformRebuildFailures);
    Reset(state, false);
    state.waveformRebuildFailures = std::move(failures);
}

bool WaveformRebuildRuntimeState::batchMiniOnly() const noexcept {
    return batchMiniOnly_;
}

void WaveformRebuildRuntimeState::setBatchMiniOnly(bool value) noexcept {
    batchMiniOnly_ = value;
}

bool WaveformRebuildRuntimeState::incrementalMiniOnly() const noexcept {
    return incrementalMiniOnly_;
}

void WaveformRebuildRuntimeState::setIncrementalMiniOnly(bool value) noexcept {
    incrementalMiniOnly_ = value;
}

}  // namespace aura::waveform_rebuild
