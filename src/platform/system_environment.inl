#pragma once

// Machine facts a scan failure report needs to be diagnosable away from the
// machine that produced it: OS build, the ANSI code page the process converts
// through, and the user's system locale.
//
// Inline like text_encoding.inl so no new platform translation unit (and no new
// CMake source list) is needed; every caller includes it from one place.

#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Platform::SystemEnvironment {

struct Snapshot {
    std::string osVersion;      // e.g. "Windows 10.0.19045"
    std::string ansiCodePage;   // e.g. "936 (GBK)"; empty when unknown
    std::string systemLocale;   // e.g. "zh-CN"; empty when unknown
};

#ifdef _WIN32

namespace detail {

inline std::string CodePageLabel(unsigned int codePage) {
    if (codePage == 0) return {};
    switch (codePage) {
        case 936: return "936 (GBK)";
        case 950: return "950 (Big5)";
        case 932: return "932 (Shift-JIS)";
        case 949: return "949 (Korean)";
        case 1252: return "1252 (Windows Latin-1)";
        case 65001: return "65001 (UTF-8)";
        default: break;
    }
    return std::to_string(codePage);
}

inline std::string FormatOsVersion() {
    // GetVersionEx lies without a manifest; RtlGetVersion reports the real build.
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    std::string text = "Windows";
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto* fn = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (fn) {
            RTL_OSVERSIONINFOW info{};
            info.dwOSVersionInfoSize = sizeof(RTL_OSVERSIONINFOW);
            if (fn(reinterpret_cast<OSVERSIONINFOW*>(&info)) == 0) {
                text += " " + std::to_string(info.dwMajorVersion) + "." +
                        std::to_string(info.dwMinorVersion) + "." +
                        std::to_string(info.dwBuildNumber);
            }
        }
    }
    return text;
}

}  // namespace detail

inline Snapshot QuerySnapshot() {
    Snapshot snapshot;
    snapshot.osVersion = detail::FormatOsVersion();
    snapshot.ansiCodePage = detail::CodePageLabel(GetACP());
    wchar_t localeName[LOCALE_NAME_MAX_LENGTH] = L"";
    if (GetUserDefaultLocaleName(localeName, LOCALE_NAME_MAX_LENGTH) > 0) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, localeName, -1, nullptr, 0, nullptr, nullptr);
        if (size > 1) {
            std::string utf8(static_cast<size_t>(size), '\0');
            if (WideCharToMultiByte(CP_UTF8, 0, localeName, -1, utf8.data(), size, nullptr, nullptr) > 0) {
                if (!utf8.empty() && utf8.back() == '\0') utf8.pop_back();
                snapshot.systemLocale = utf8;
            }
        }
    }
    return snapshot;
}

#else

inline Snapshot QuerySnapshot() {
    return {};
}

#endif

}  // namespace Platform::SystemEnvironment
