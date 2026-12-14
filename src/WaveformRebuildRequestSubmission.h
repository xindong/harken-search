#pragma once

#include "AsyncWorker.h"

#include <cstdint>
#include <string>

namespace aura::waveform_rebuild {

enum class WaveformRebuildSubmissionResult {
    Submitted,
    Rejected,
};

struct WaveformRebuildSubmissionRequest {
    const std::string& filePath;
    int64_t fileId = 0;
    bool miniOnly = false;
    bool fullRebuild = false;
};

class WaveformRebuildSubmissionPort {
public:
    virtual ~WaveformRebuildSubmissionPort() = default;

    virtual bool submitFull(const std::string& filePath, int64_t fileId, bool miniOnly) = 0;
    virtual bool submitMini(const std::string& filePath) = 0;
    virtual bool submitDetail(
        const std::string& filePath,
        int64_t fileId) = 0;
};

class WaveformWorkerRebuildSubmissionPort final
    : public WaveformRebuildSubmissionPort {
public:
    explicit WaveformWorkerRebuildSubmissionPort(
        WaveformWorker& worker) noexcept;

    bool submitFull(const std::string& filePath, int64_t fileId, bool miniOnly) override;
    bool submitMini(const std::string& filePath) override;
    bool submitDetail(
        const std::string& filePath,
        int64_t fileId) override;

private:
    WaveformWorker& worker_;
};

WaveformRebuildSubmissionResult SubmitWaveformRebuildRequest(
    WaveformRebuildSubmissionPort& port,
    const WaveformRebuildSubmissionRequest& request);

}  // namespace aura::waveform_rebuild
