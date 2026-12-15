#pragma once

#include <string>

namespace Platform::ScanFailureDialogs {

// @stage7-contract
// API contract: Runs synchronously on the UI thread, borrows the optional
// native owner only for the modal call, and returns an owned UTF-8 path. Empty
// remains cancel/failure; the owner is not retained after return. The suggested
// name only pre-fills the dialog and never decides the destination by itself.
std::string SaveScanFailureCsvFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8);

// Same dialog for the diagnostics bundle the "export diagnostics" button writes.
// Separate entry point only because the native filter and default extension
// differ from the CSV export.
std::string SaveScanFailureDiagnosticsFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8);

}  // namespace Platform::ScanFailureDialogs
