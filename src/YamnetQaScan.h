#pragma once

#include "YamnetQaScanGate.h"

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <string>
#include <thread>

class YamnetQaScan {
public:
    struct Snapshot {
        YamnetQaScanGate::Phase phase = YamnetQaScanGate::Phase::Idle;
        bool enabled = false;
        bool foregroundBusy = false;
        int modelSessions = 0;
        std::size_t indexed = 0;
        std::size_t skipped = 0;
        std::size_t failed = 0;
        std::string error;
    };

    ~YamnetQaScan();
    bool Start(const std::string& library);
    void Update(const std::string& library, bool foregroundBusy);
    void SetEnabled(bool enabled);
    bool Pause(bool paused);
    void Cancel();
    void Shutdown();
    Snapshot GetSnapshot() const;

private:
    void Run(const std::string& library) noexcept;
    bool WaitForBackground();

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    YamnetQaScanGate gate_;
    Snapshot snapshot_;
    std::thread worker_;
};
