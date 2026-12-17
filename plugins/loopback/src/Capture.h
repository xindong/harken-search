#pragma once

#include "History.h"

#include <atomic>
#include <string>
#include <thread>

namespace harken::loopback {

struct Endpoint {
    std::string id;
    std::string name;
};

struct CaptureSettings {
    std::string endpointId;
    unsigned rollingSeconds = 60;
    std::filesystem::path scratch;
};

enum class CaptureError { None, Endpoint, Format, Start, Disconnected, Write, Memory };

class Capture final {
public:
    ~Capture();
    static std::vector<Endpoint> Endpoints();
    bool Start(CaptureSettings settings);
    void Stop();
    bool Busy() const { return busy_; }
    CaptureError Error() const { return error_; }
    long StatusCode() const { return statusCode_; }
    History& Audio() { return history_; }
    const History& Audio() const { return history_; }

private:
    void Run(const CaptureSettings& settings);

    History history_;
    std::thread thread_;
    std::atomic_bool busy_{false};
    std::atomic_bool stop_{false};
    std::atomic<CaptureError> error_{CaptureError::None};
    std::atomic_long statusCode_{0};
};

}
