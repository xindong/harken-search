#pragma once

#include <chrono>
#include <optional>

namespace Platform::MacOS {

class StartupProgress {
public:
    using Clock = std::chrono::steady_clock;
    enum class Phase {
        Inactive = -1,
        OpenDatabase = 0,
        WaitForDatabase,
        PrepareLibrary,
        StartSearch,
        WaitForResults,
        PrepareCovers,
        WarmCovers,
        Ready,
    };
    static constexpr int total = static_cast<int>(Phase::Ready);

    Phase phase() const { return phase_; }
    int completed() const { return static_cast<int>(phase_); }
    bool active() const { return phase_ != Phase::Inactive; }

    bool showSlowHint(Clock::time_point now) const {
        return active() && phase_ != Phase::Ready &&
               now - phaseSince_ >= std::chrono::seconds(5);
    }

    void start(Clock::time_point now = Clock::now()) {
        cancel();
        phase_ = Phase::OpenDatabase;
        phaseSince_ = now;
    }

    void advance(Clock::time_point now = Clock::now()) {
        if (active() && completed() < static_cast<int>(Phase::WarmCovers)) {
            phase_ = static_cast<Phase>(completed() + 1);
            phaseSince_ = now;
        }
    }

    bool finishWarmup(bool settled, bool timedOut, Clock::time_point now = Clock::now()) {
        if (phase_ != Phase::WarmCovers || (!settled && !timedOut)) return false;
        phase_ = Phase::Ready;
        phaseSince_ = now;
        return true;
    }

    void presented(Clock::time_point now) {
        if (phase_ == Phase::OpenDatabase && !openingFrame_) openingFrame_ = now;
        if (phase_ == Phase::Ready && !finalFrame_) finalFrame_ = now;
    }

    bool canRender(Clock::time_point now) {
        if (openingFrame_) {
            if (now - *openingFrame_ < std::chrono::milliseconds(100)) return false;
            openingFrame_.reset();
        }
        if (!finalFrame_) return true;
        if (now - *finalFrame_ < std::chrono::milliseconds(200)) return false;
        cancel();
        return true;
    }

    void cancel() {
        phase_ = Phase::Inactive;
        openingFrame_.reset();
        finalFrame_.reset();
    }

private:
    Phase phase_ = Phase::Inactive;
    Clock::time_point phaseSince_{};
    std::optional<Clock::time_point> openingFrame_;
    std::optional<Clock::time_point> finalFrame_;
};

}
