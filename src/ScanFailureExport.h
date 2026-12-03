#pragma once

// One stored scan failure report written as the CSV the maintenance page offers.
//
// The store owns the rows; this file owns the user-facing column titles, so the
// button the user clicks and any other caller (the isolation QA channel) produce
// exactly the same file.
//
// UI thread only: the titles come from Localization.

#include "Localization.h"
#include "ScanFailureClassification.h"
#include "ScanFailureHistory.h"

#include <string>
#include <vector>

namespace HarkenSearch {

inline std::vector<std::string> ScanFailureCsvCategoryLabels() {
    return {L(ScanUi_FailedPath), L(ScanUi_FailedRead), L(ScanUi_FailedEmpty), L(ScanUi_FailedSave),
            L(ScanUi_FailedOther)};
}

inline ScanFailureCsvColumns ScanFailureCsvColumnsForLocale() {
    ScanFailureCsvColumns columns;
    columns.scannedAt = L(ScanFailureCsv_Time);
    columns.folders = L(ScanFailureCsv_Folders);
    columns.file = L(ScanFailureCsv_File);
    columns.path = L(ScanFailureCsv_Path);
    columns.category = L(ScanFailureCsv_Category);
    columns.reason = L(ScanFailureCsv_Reason);
    columns.represented = L(ScanFailureCsv_Represented);
    return columns;
}

// Returns false with a short reason in error when nothing was written.
inline bool ExportScanFailureReportCsv(const ScanFailureReport& report, const std::string& pathUtf8,
                                      std::string* error) {
    return WriteScanFailureReportCsvFile(pathUtf8, report, ScanFailureCsvColumnsForLocale(),
                                        ScanFailureCsvCategoryLabels(), error);
}

}  // namespace HarkenSearch
