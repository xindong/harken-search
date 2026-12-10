#include "platform/scan_failure_export_dialog.h"

#include "Localization.h"
#include "Utils.h"  // GetDefaultDbDirWide: start the dialog beside the library.
#include "platform/text_encoding.h"
#include "platform/text_encoding.inl"

#include <array>
#include <string>

#include <commdlg.h>
#include <windows.h>

namespace Platform::ScanFailureDialogs {
namespace {
using namespace std::string_literals;

std::wstring CsvFilter() {
    // Runtime-localized filter so a language change takes effect immediately.
    return std::wstring(Lw(Dlg_FilterCsv)) + L"\0*.csv\0"s +
        std::wstring(Lw(Dlg_FilterAllFiles)) + L"\0*.*\0"s;
}

std::wstring JsonFilter() {
    return std::wstring(Lw(Dlg_FilterJsonFiles)) + L"\0*.json\0"s +
        std::wstring(Lw(Dlg_FilterAllFiles)) + L"\0*.*\0"s;
}

void CopyInitialName(std::array<wchar_t, MAX_PATH>& fileBuffer, const std::string& nameUtf8) {
    const std::wstring initialName = TextEncoding::Utf8ToWide(nameUtf8);
    wcsncpy_s(fileBuffer.data(), fileBuffer.size(), initialName.c_str(), _TRUNCATE);
}

// One save dialog; extension and filter are the only difference between the
// failure CSV and the diagnostics JSON.
std::string RunSaveDialog(void* ownerWindow, const std::string& suggestedNameUtf8,
                          const std::wstring& filterBuf, const wchar_t* defaultExtension) {
    OPENFILENAMEW ofn = {};
    std::array<wchar_t, MAX_PATH> fileBuffer{};
    // Default beside the library's own exports, not in the app folder.
    const std::wstring initialDir = GetDefaultDbDirWide();
    CopyInitialName(fileBuffer, suggestedNameUtf8);

    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(ownerWindow);
    ofn.lpstrFilter = filterBuf.c_str();
    ofn.lpstrFile = fileBuffer.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuffer.size());
    ofn.lpstrInitialDir = initialDir.empty() ? nullptr : initialDir.c_str();
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrDefExt = defaultExtension;
    const std::wstring titleBuf = Lw(Dlg_TitleExportScanFailures);

    ofn.lpstrTitle = titleBuf.c_str();
    if (!GetSaveFileNameW(&ofn)) return "";
    return TextEncoding::WideToUtf8(std::wstring(fileBuffer.data()));
}

}  // namespace

std::string SaveScanFailureCsvFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8) {
    return RunSaveDialog(ownerWindow, suggestedNameUtf8, CsvFilter(), L"csv");
}

std::string SaveScanFailureDiagnosticsFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8) {
    return RunSaveDialog(ownerWindow, suggestedNameUtf8, JsonFilter(), L"json");
}

}  // namespace Platform::ScanFailureDialogs
