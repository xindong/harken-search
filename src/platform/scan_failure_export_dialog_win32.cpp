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

void CopyInitialName(std::array<wchar_t, MAX_PATH>& fileBuffer, const std::string& nameUtf8) {
    const std::wstring initialName = TextEncoding::Utf8ToWide(nameUtf8);
    wcsncpy_s(fileBuffer.data(), fileBuffer.size(), initialName.c_str(), _TRUNCATE);
}

}  // namespace

std::string SaveScanFailureCsvFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8) {
    OPENFILENAMEW ofn = {};
    std::array<wchar_t, MAX_PATH> fileBuffer{};
    // Default beside the library's own exports, not in the app folder.
    const std::wstring initialDir = GetDefaultDbDirWide();
    CopyInitialName(fileBuffer, suggestedNameUtf8);

    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(ownerWindow);
    const std::wstring filterBuf = CsvFilter();
    ofn.lpstrFilter = filterBuf.c_str();
    ofn.lpstrFile = fileBuffer.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuffer.size());
    ofn.lpstrInitialDir = initialDir.empty() ? nullptr : initialDir.c_str();
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrDefExt = L"csv";
    const std::wstring titleBuf = Lw(Dlg_TitleExportScanFailures);

    ofn.lpstrTitle = titleBuf.c_str();
    if (!GetSaveFileNameW(&ofn)) return "";
    return TextEncoding::WideToUtf8(std::wstring(fileBuffer.data()));
}

}  // namespace Platform::ScanFailureDialogs
