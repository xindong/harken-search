#pragma once

// How one scan failure row explains itself.
//
// The scanner records a single message per failed file, usually in English and
// often as "what went wrong: path (system detail)". Users cannot act on that,
// so every category is turned into a plain-language reason plus a next step and
// the recorded system detail. Sizes recorded for a "too small" skip are read
// back so the explanation states the real condition instead of a copy.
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
    std::string reason;     // localized reason, empty when the row keeps raw text
    std::string advice;     // what the user can do about it
    std::string condition;  // recorded system detail, without the "System said" prefix
    std::string path;       // file the row is about, empty when not named
    std::string raw;        // recorded message, set when nothing is explained
};

inline int ScanFailureSizeInt(std::uint64_t value) {
    const auto cap = static_cast<std::uint64_t>(std::numeric_limits<int>::max());
    return static_cast<int>(value > cap ? cap : value);
}

inline std::string ScanFailureTrimmed(std::string text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

// The recorded detail in the trailing "(...)" of a message, e.g. the decoder's
// own note in "Failed to read audio metadata: X:/a.wav (bad WAV header)".
// Messages that end with a path keep their whole text instead.
inline std::string ScanFailureDiagnosticText(const std::string& error) {
    if (error.size() < 4 || error.back() != ')') return {};
    const auto open = error.rfind(" (");
    if (open == std::string::npos || open + 3 >= error.size()) return {};
    return ScanFailureTrimmed(error.substr(open + 2, error.size() - open - 3));
}

inline ScanFailureDetailText DescribeScanFailure(const std::string& error) {
    ScanFailureDetailText detail;
    const auto category = ClassifyScanFailure(error);
    const auto starts = [&error](const char* prefix) { return error.rfind(prefix, 0) == 0; };

    if (category == ScanFailureCategory::Empty) {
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
    } else if (category == ScanFailureCategory::Read) {
        const bool stalled = IsDiskFailure(error, kDiskStalledNote);
        if (stalled || IsDiskFailure(error, kDiskReadErrorNote)) {
            detail.reason = stalled ? L(ScanUi_DiskStalledReason) : L(ScanUi_DiskReadReason);
            detail.advice = L(ScanUi_DiskReadAdvice);
        } else {
            detail.reason = L(ScanUi_ReadFailureReason);
            detail.advice = L(ScanUi_ReadFailureAdvice);
        }
        detail.path = ScanFailurePathText(error);
        detail.condition = ScanFailureDiagnosticText(error);
    } else if (category == ScanFailureCategory::Path) {
        detail.path = ScanFailurePathText(error);
        if (starts("Scan_NetworkLibraryUnreachable")) {
            detail.reason = L(Scan_NetworkLibraryUnreachable);
            detail.advice = L(ScanUi_NetworkAction);
        } else if (IsScanFailureEntryRead(error)) {
            detail.reason = L(ScanUi_EntryUnreadableReason);
            detail.advice = L(ScanUi_EntryUnreadableAdvice);
        } else if (starts("Path not found") || starts("File not found")) {
            detail.reason = L(ScanUi_PathMissingReason);
            detail.advice = L(ScanUi_PathAdvice);
        } else {
            detail.reason = L(ScanUi_PathFolderReason);
            detail.advice = L(ScanUi_PathAdvice);
        }
        detail.condition = ScanFailureDiagnosticText(error);
    } else if (category == ScanFailureCategory::Save) {
        detail.path = ScanFailurePathText(error);
        if (starts("Failed to save cover thumb")) {
            detail.reason = L(ScanUi_SaveCoverReason);
        } else if (starts("Failed to snapshot rollback")) {
            detail.reason = L(ScanUi_SaveRollbackReason);
            detail.advice = L(ScanUi_SaveFailureAdvice);
        } else {
            detail.reason = L(ScanUi_SaveFailureReason);
            detail.advice = L(ScanUi_SaveFailureAdvice);
        }
        detail.condition = ScanFailureDiagnosticText(error);
    } else {
        detail.path = ScanFailurePathText(error);
        detail.reason = L(ScanUi_OtherFailureReason);
        detail.advice = L(ScanUi_OtherFailureAdvice);
        detail.condition = ScanFailureDiagnosticText(error);
    }
    // Without a detail or a path, keep the recorded message as the condition so
    // the row still says what the system reported.
    if (detail.condition.empty() && detail.path.empty()) detail.condition = ScanFailureTrimmed(error);
    if (detail.reason.empty()) {
        detail.raw = error;
        detail.path.clear();
        detail.condition.clear();
    }
    return detail;
}

// True when the row has its own explanation and should not print the recorded
// message. Callers draw reason, advice, condition and path; raw text is their
// fallback.
inline bool ScanFailureHasExplanation(const ScanFailureDetailText& detail) {
    return !detail.reason.empty();
}

// The recorded system detail as one localized line, empty when nothing was kept.
inline std::string ScanFailureConditionLine(const ScanFailureDetailText& detail) {
    if (detail.condition.empty()) return {};
    LedgerText line;
    line.setKeyStr(LStr::ScanUi_SystemSaysFmt, detail.condition);
    return line.Render();
}

}  // namespace HarkenSearch
