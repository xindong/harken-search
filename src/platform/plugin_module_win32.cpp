#include "platform/plugin_module.h"

#include "platform/system.h"
#include "platform/text_encoding.inl"

#include <windows.h>
#include <aclapi.h>
#include <malloc.h>
#include <sddl.h>
#include <shlobj.h>

#include <algorithm>

namespace Platform::PluginModule {
namespace {

std::wstring Native(const std::string& path) {
    auto wide = TextEncoding::Utf8ToWide(path);
    std::replace(wide.begin(), wide.end(), L'/', L'\\');
    return wide;
}

std::string KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::string folder;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) folder = TextEncoding::WideToUtf8(path);
    CoTaskMemFree(path);
    return folder;
}

wchar_t g_root[MAX_PATH], g_note[MAX_PATH];

int Caught(const EXCEPTION_POINTERS* info, std::uint32_t* code) {
    *code = info->ExceptionRecord->ExceptionCode;
    return EXCEPTION_EXECUTE_HANDLER;
}

}

std::string SharedFolder(const std::string& name) {
    auto folder = KnownFolder(FOLDERID_ProgramData);
    if (folder.empty()) return {};
    std::replace(folder.begin(), folder.end(), '\\', '/');
    return folder + "/" + name;
}

std::string MusicFolder() { return KnownFolder(FOLDERID_Music); }

bool PointerOverOtherProgram() {
    POINT pointer{};
    DWORD owner = 0;
    const HWND window = GetCursorPos(&pointer) ? WindowFromPoint(pointer) : nullptr;
    return window && window != GetDesktopWindow() && GetWindowThreadProcessId(window, &owner) && owner != GetCurrentProcessId();
}

bool SecureFolder(const std::string& path) {
    const bool elevated = CurrentProcessIsElevated();
    const HANDLE folder = CreateFileW(Native(path).c_str(),
                                      FILE_READ_ATTRIBUTES | (elevated ? READ_CONTROL | WRITE_DAC | WRITE_OWNER : 0),
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (folder == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    bool secured = GetFileInformationByHandle(folder, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                   !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    if (secured && elevated) {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        PSID owner = nullptr;
        PACL access = nullptr;
        BOOL present = FALSE, inherited = FALSE;
        secured = ConvertStringSecurityDescriptorToSecurityDescriptorW(
                      L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)", SDDL_REVISION_1, &descriptor, nullptr) &&
                  GetSecurityDescriptorOwner(descriptor, &owner, &inherited) &&
                  GetSecurityDescriptorDacl(descriptor, &present, &access, &inherited) &&
                  SetSecurityInfo(folder, SE_FILE_OBJECT,
                                  OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                  owner, nullptr, access, nullptr) == ERROR_SUCCESS;
        if (descriptor) LocalFree(descriptor);
    }
    CloseHandle(folder);
    return secured;
}

Module::~Module() {
    if (file_) CloseHandle(file_);
}

bool Module::Pin(const std::string& path) {
    const HANDLE file = CreateFileW(Native(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    if (file_) CloseHandle(file_);
    file_ = file;
    path_ = path;
    return true;
}

void* Module::Load(const char* function) {
    if (!file_) return nullptr;
    // Only System32 is searched for what the library itself needs.
    const HMODULE library = LoadLibraryExW(Native(path_).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    CloseHandle(file_);
    file_ = nullptr;
    return library ? reinterpret_cast<void*>(GetProcAddress(library, function)) : nullptr;
}

bool Guarded(void (*call)(void*), void* context, std::uint32_t* code) noexcept {
    std::uint32_t caught = 0;
    __try {
        call(context);
        return true;
    } __except (Caught(GetExceptionInformation(), &caught)) {
        if (caught == EXCEPTION_STACK_OVERFLOW) _resetstkoflw();
        if (code) *code = caught;
        return false;
    }
}

void WatchCrashes(const std::string& root, const std::string& note) {
    const auto folder = Native(root) + L"\\", file = Native(note);
    if (folder.size() >= MAX_PATH || file.size() >= MAX_PATH) return;
    wcscpy_s(g_root, folder.c_str());
    wcscpy_s(g_note, file.c_str());
}

// Runs inside the crash handler: no heap, no locks of ours.
bool NoteCrash(const void* address) noexcept {
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH]{};
    const auto length = wcslen(g_root);
    if (length == 0 ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module) ||
        !GetModuleFileNameW(module, path, MAX_PATH) || _wcsnicmp(path, g_root, length) != 0) return false;
    char text[MAX_PATH]{};
    DWORD count = 0;
    for (const wchar_t* c = path + length; *c && count < MAX_PATH - 1; ++c)
        text[count++] = *c == L'\\' ? '/' : *c < 0x80 ? static_cast<char>(*c) : '?';
    const HANDLE file = CreateFileW(g_note, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool saved = WriteFile(file, text, count, &written, nullptr) && written == count;
    CloseHandle(file);
    return saved;
}

}
