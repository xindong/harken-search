#pragma once

#include <string>

class YamnetQaScanGate {
public:
    enum class Phase { Idle, Running, Paused, Cancelling, Completed, Cancelled, Failed };

    bool Enabled() const noexcept { return enabled_; }
    bool Active() const noexcept { return active_; }
    bool Cancelled() const noexcept { return cancelled_; }
    bool CanProcess() const noexcept { return active_ && !cancelled_ && !paused_ && !foregroundBusy_; }

    Phase CurrentPhase() const noexcept {
        if (!active_) return terminalPhase_;
        if (cancelled_) return Phase::Cancelling;
        return paused_ ? Phase::Paused : Phase::Running;
    }

    void SetEnabled(bool enabled) noexcept {
        enabled_ = enabled;
        if (!enabled) Cancel();
    }

    bool TryStart(const std::string& library) {
        if (!enabled_ || active_ || library.empty()) return false;
        library_ = library;
        active_ = true;
        cancelled_ = false;
        paused_ = false;
        return true;
    }

    bool SetPaused(bool paused) noexcept {
        if (!active_ || cancelled_) return false;
        paused_ = paused;
        return true;
    }

    void SetForegroundBusy(bool busy) noexcept { foregroundBusy_ = busy; }

    void ObserveLibrary(const std::string& library) {
        if (library_ == library) return;
        library_ = library;
        SetEnabled(false);
    }

    void Cancel() noexcept {
        if (active_) cancelled_ = true;
    }

    void Finish(Phase phase) noexcept {
        terminalPhase_ = cancelled_ ? Phase::Cancelled : phase;
        active_ = false;
        cancelled_ = false;
        paused_ = false;
    }

private:
    std::string library_;
    Phase terminalPhase_ = Phase::Idle;
    bool enabled_ = false;
    bool active_ = false;
    bool cancelled_ = false;
    bool paused_ = false;
    bool foregroundBusy_ = false;
};
