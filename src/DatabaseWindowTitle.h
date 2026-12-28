#pragma once

#include "Localization.h"
#include "Utils.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

inline std::string BuildDatabaseWindowTitleUtf8(const std::string& path, std::int64_t fileCount) {
    const auto name = GetDatabaseDisplayNameUtf8(path);
    const auto count = static_cast<long long>(fileCount);
    const char* format = L(WinTitle_DatabaseFmt);
    const int length = std::snprintf(nullptr, 0, format, name.c_str(), count);
    if (length < 0) return name;
    std::string title(static_cast<size_t>(length), '\0');
    std::snprintf(title.data(), title.size() + 1, format, name.c_str(), count);
    return title;
}

// UI-thread state. Only committed batches, never discovered paths or the
// current tab's filtered row count, can advance the title during a scan.
class DatabaseWindowTitleRefresh {
public:
    using Clock = std::chrono::steady_clock;

    void request() {
        pending_ = true;
        retryAfter_ = {};
    }

    void observe(std::uint64_t revision, bool scanning, bool waitingForRefresh) {
        // Other writers (including folder removal) bump the library revision.
        // The final refresh may wait for a modal scan summary to be dismissed.
        if ((revision_ && *revision_ != revision) || (wasScanning_ && !scanning) ||
            (waitingForRefresh && !wasWaiting_)) {
            request();
        }
        if (!scanning) nextBatch_ = {};
        revision_ = revision;
        wasScanning_ = scanning;
        wasWaiting_ = waitingForRefresh;
    }

    bool due(Clock::time_point now) const {
        return pending_ && !reading_ && now >= nextBatch_ && now >= retryAfter_;
    }
    bool reading() const { return reading_; }
    void started(Clock::time_point now) {
        pending_ = false;
        reading_ = true;
        if (wasScanning_) nextBatch_ = now + std::chrono::seconds(2);
    }
    bool shouldPublish(bool success, std::int64_t count, Clock::time_point now) {
        reading_ = false;
        if (!success) {
            // Keep the last good title. Retry a busy read once, then wait for a new change.
            if (!pending_ && retryAfter_ == Clock::time_point{}) {
                pending_ = true;
                retryAfter_ = now + std::chrono::seconds(2);
            }
            return false;
        }
        // A newer commit may have overtaken this read. Metadata-only revisions
        // and dismissing an already counted scan summary need no native write.
        if (due(now) || displayed_ == count) return false;
        displayed_ = count;
        return true;
    }

private:
    bool pending_ = false;
    bool reading_ = false;
    bool wasScanning_ = false;
    bool wasWaiting_ = false;
    std::optional<std::uint64_t> revision_;
    std::optional<std::int64_t> displayed_;
    Clock::time_point nextBatch_{};
    Clock::time_point retryAfter_{};
};
