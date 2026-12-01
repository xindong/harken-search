#pragma once

// How one scan failure row explains itself.
//
// The scanner records a single message per failed file and shows it verbatim.
// For the "no usable audio" bucket that message is a decoder note the user
// cannot act on ("Audio file too small to decode: ..."). This file turns that
// bucket into a reason plus a next step, using the sizes the scanner recorded,
// and leaves every other bucket with its recorded text.
//
// UI thread only: the texts come from Localization, like every other L() call.

#include "Localization.h"
#include "ScanDialogPresentation.h"
#include "ScanFailureClassification.h"

#include <cstdint>
#include <limits>
#include <string>

namespace HarkenSearch {

struct ScanFailureDetailText {
    std::string reason;  // localized reason, empty when the row keeps raw text
    std::string advice;  // what the user can do about it
    std::string path;    // file the row is about, empty when not named
    std::string raw;     // recorded message, set when nothing is explained
};

inline int ScanFailureSizeInt(std::uint64_t value) {
    const auto cap = static_cast<std::uint64_t>(std::numeric_limits<int>::max());
    return static_cast<int>(value > cap ? cap : value);
}

inline ScanFailureDetailText DescribeScanFailure(const std::string& error) {
    ScanFailureDetailText detail;
    if (ClassifyScanFailure(error) != ScanFailureCategory::Empty) {
        detail.raw = error;
        return detail;
    }
    detail.path = ScanFailurePathText(error);
    std::uint64_t bytes = 0;
    std::uint64_t minimum = 0;
    if (ParseScanFailureTooSmallSizes(error, bytes, minimum)) {
        // Two keyed parts: one sentence in every language, and the numbers come
        // from the report, not from a hardcoded copy.
        LedgerText reason;
        reason.setKeyInt(LStr::ScanUi_EmptyTooSmallBytesFmt, ScanFailureSizeInt(bytes));
        LedgerText cut;
        cut.setKeyInt(LStr::ScanUi_EmptyTooSmallMinimumFmt, ScanFailureSizeInt(minimum));
        reason += cut;
        detail.reason = reason.Render();
        detail.advice = L(ScanUi_EmptyTooSmallAdvice);
    } else {
        // Reports written before the sizes were recorded stay honest: no numbers.
        detail.reason = L(ScanUi_EmptyReason);
        detail.advice = L(ScanUi_EmptyAdvice);
    }
    if (detail.reason.empty()) {
        detail.raw = error;
        detail.path.clear();
    }
    return detail;
}

// True when the row has its own explanation and should not print the recorded
// message. Callers draw reason, advice and path; raw text is their fallback.
inline bool ScanFailureHasExplanation(const ScanFailureDetailText& detail) {
    return !detail.reason.empty();
}

}  // namespace HarkenSearch
