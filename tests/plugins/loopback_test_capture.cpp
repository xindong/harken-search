// Stands in for the sound card: ten seconds of a known signal, all there at once. The source "long" has 70,
// "growing" one more when it is stopped, and "flowing" a tenth more every millisecond.
#include "Capture.h"

namespace harken::loopback {

std::vector<Endpoint> Capture::Endpoints() { return {{"first", "First"}, {"second", "Second"}}; }

Capture::~Capture() {
    Stop();
    if (thread_.joinable()) thread_.join();
}

bool Capture::Start(CaptureSettings settings) {
    if (busy_) return false;
    if (thread_.joinable()) thread_.join();
    stop_ = false;
    error_ = CaptureError::None;
    if (settings.endpointId == "gone") {
        error_ = CaptureError::Endpoint;
        return true;
    }
    if (!history_.Begin(48000, settings.rollingSeconds, settings.scratch)) {
        error_ = CaptureError::Write;
        return true;
    }
    std::vector<float> samples((settings.endpointId == "long" ? 3360000 : 480000) * 2);
    for (size_t frame = 0; frame < samples.size() / 2; ++frame) {
        samples[frame * 2] = static_cast<float>(frame) / 960000;
        samples[frame * 2 + 1] = -samples[frame * 2];
    }
    history_.Append(samples.data(), samples.size() / 2);
    busy_ = true;
    thread_ = std::thread([this, unplugged = settings.endpointId == "unplugged", growing = settings.endpointId == "growing",
                           flowing = settings.endpointId == "flowing"] {
        while (!stop_ && !unplugged) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (flowing) history_.Append(nullptr, 48000);
        }
        if (growing) history_.Append(nullptr, 48000);
        history_.Stop();
        if (unplugged) error_ = CaptureError::Disconnected;
        busy_ = false;
    });
    return true;
}

void Capture::Stop() { stop_ = true; }

}
