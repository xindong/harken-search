#pragma once

struct AppState;
struct WaveformResult;

namespace aura::waveform_rebuild {

class WaveformRebuildRuntimeState {
public:
    void Reset(AppState& state, bool cancelWorkerQueue);
    void RecordFailure(AppState& state, const WaveformResult& result);
    void Complete(AppState& state);

    bool batchMiniOnly() const noexcept;
    void setBatchMiniOnly(bool value) noexcept;

    bool incrementalMiniOnly() const noexcept;
    void setIncrementalMiniOnly(bool value) noexcept;

private:
    bool batchMiniOnly_ = false;
    bool incrementalMiniOnly_ = false;
};

}  // namespace aura::waveform_rebuild
