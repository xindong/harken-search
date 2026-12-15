// macOS implementation of the Harken user data layout contract.
//
// Windows keeps its layout in harken_user_data_layout.cpp +
// harken_legacy_data_migrator.cpp, which are built against LOCALAPPDATA /
// APPDATA and the Auro/Aris migrations of that platform. macOS has neither, so
// this file implements the same contract against the directory macOS already
// uses for this product: ~/Library/Application Support/ArisAudio, the same
// folder Platform::GetAppDataDir() returns. No new location is invented and no
// Windows data is migrated, because there is none to find on this platform.

#include "harken_user_data_layout.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <system_error>

#ifndef _WIN32

namespace Platform::HarkenUserData {
namespace {

namespace fs = std::filesystem;

std::optional<Layout> g_layoutCached;
std::optional<ThesaurusFile> g_thesaurusCached;

// wchar_t is UTF-32 on macOS, so a code point maps to exactly one wchar_t.
void AppendUtf8(std::string& out, std::uint32_t codePoint) {
    if (codePoint <= 0x7F) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

bool IsFile(const fs::path& path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}

std::uintmax_t FileSize(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? 0 : size;
}

bool UsableThesaurusFile(const fs::path& path) {
    if (!IsFile(path) || FileSize(path) == 0) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) return false;
    char first = 0;
    in.read(&first, 1);
    if (!in.good()) return false;
    return first == '{' || first == '[';
}

void EnsureDirectory(const fs::path& path) {
    if (path.empty()) return;
    std::error_code error;
    fs::create_directories(path, error);
}

std::wstring AppSupportRootWide() {
    const char* home = std::getenv("HOME");
    if (!home || home[0] == '\0') return {};
    return Utf8ToWidePath(std::string(home) + "/Library/Application Support");
}

std::wstring NormalizeRoot(const std::wstring& root) {
    if (root.empty()) return {};
    std::error_code error;
    const fs::path normalized = fs::weakly_canonical(fs::path(WideToUtf8Path(root)), error);
    return Utf8ToWidePath(error ? WideToUtf8Path(root) : normalized.string());
}

}  // namespace

bool PreviewIsolationActive() {
#if defined(ARIS_PREVIEW_ISOLATION) && ARIS_PREVIEW_ISOLATION
    return true;
#else
    const char* enabled = std::getenv("ARIS_PREVIEW_ISOLATION");
    return enabled && std::string(enabled) == "1";
#endif
}

bool HostUserStateWritesSuppressed() {
    const char* raw = std::getenv("HARKEN_TEST_NO_USER_STATE");
    if (!raw || raw[0] == '\0') return false;
    std::string value(raw);
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value == "1" || value == "true" || value == "yes" || value == "on";
}

std::string PreviewIsolationRootUtf8() {
#if defined(ARIS_PREVIEW_ISOLATION) && ARIS_PREVIEW_ISOLATION
    return ARIS_PREVIEW_ISOLATION_ROOT_UTF8;
#else
    return {};
#endif
}

bool PreviewIsolationAllowsDataPathUtf8(const std::string& pathUtf8) {
    if (!PreviewIsolationActive()) return true;
    namespace fsys = std::filesystem;
    const fsys::path root(PreviewIsolationRootUtf8());
    const fsys::path path(pathUtf8);
    if (!root.is_absolute() || !path.is_absolute()) return false;

    std::error_code error;
    const auto canonicalRoot = fsys::canonical(root, error);
    if (error || canonicalRoot == canonicalRoot.root_path()) return false;
    const auto canonicalPath = fsys::weakly_canonical(path, error);
    if (error) return false;
    return std::mismatch(canonicalRoot.begin(), canonicalRoot.end(),
                         canonicalPath.begin(), canonicalPath.end()).first == canonicalRoot.end();
}

void ApplyPreviewIsolationProcessEnvironment() {
    // The isolation environment variables (LOCALAPPDATA/APPDATA/TEMP) are the
    // Windows test-host contract. macOS is isolated with HOME and TMPDIR by the
    // caller, so there is nothing to rewrite here and nothing is pretended.
}

Roots ResolveRoots() {
    Roots roots;
    // macOS keeps user data under Application Support only; there is no
    // separate roaming and local root.
    roots.roamingAppData = AppSupportRootWide();
    roots.localAppData = roots.roamingAppData;
    return roots;
}

std::wstring CanonicalRoot(const Roots& roots) {
    if (roots.localAppData.empty()) return {};
    return NormalizeRoot(roots.localAppData) + L"/ArisAudio";
}

std::wstring CanonicalDatabaseDir(const Roots& roots) {
    const std::wstring root = CanonicalRoot(roots);
    if (root.empty()) return {};
    return root + L"/Database";
}

std::wstring CanonicalSettingsDir(const Roots& roots) {
    return CanonicalRoot(roots);
}

std::wstring CanonicalUpdatesDir(const Roots& roots) {
    const std::wstring root = CanonicalRoot(roots);
    if (root.empty()) return {};
    return root + L"/updates";
}

std::string WideToUtf8Path(const std::wstring& value) {
    std::string out;
    out.reserve(value.size());
    for (const wchar_t character : value) {
        AppendUtf8(out, static_cast<std::uint32_t>(character));
    }
    return out;
}

std::wstring Utf8ToWidePath(const std::string& value) {
    std::wstring out;
    out.reserve(value.size());
    for (std::size_t index = 0; index < value.size();) {
        const unsigned char lead = static_cast<unsigned char>(value[index]);
        std::uint32_t codePoint = lead;
        std::size_t extra = 0;
        if (lead < 0x80) {
            extra = 0;
        } else if ((lead & 0xE0) == 0xC0) {
            codePoint = lead & 0x1F;
            extra = 1;
        } else if ((lead & 0xF0) == 0xE0) {
            codePoint = lead & 0x0F;
            extra = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            codePoint = lead & 0x07;
            extra = 3;
        } else {
            // Invalid lead byte: keep it verbatim rather than dropping input.
            out.push_back(static_cast<wchar_t>(lead));
            ++index;
            continue;
        }
        if (index + extra >= value.size()) {
            out.push_back(static_cast<wchar_t>(lead));
            ++index;
            continue;
        }
        for (std::size_t offset = 1; offset <= extra; ++offset) {
            codePoint = (codePoint << 6) | (static_cast<unsigned char>(value[index + offset]) & 0x3F);
        }
        out.push_back(static_cast<wchar_t>(codePoint));
        index += extra + 1;
    }
    return out;
}

Layout EnsureLayout() {
    if (g_layoutCached.has_value()) return *g_layoutCached;
    Layout layout;
    const Roots roots = ResolveRoots();
    layout.localAppData = roots.localAppData;
    layout.roamingAppData = roots.roamingAppData;
    layout.canonicalRoot = CanonicalRoot(roots);
    layout.activeSettingsDir = CanonicalSettingsDir(roots);
    layout.activeDatabaseDir = CanonicalDatabaseDir(roots);
    layout.activeUpdatesDir = CanonicalUpdatesDir(roots);
    layout.kind = LayoutKind::FreshInstall;
    layout.readOnly = false;
    if (!layout.activeSettingsDir.empty()) {
        EnsureDirectory(fs::path(WideToUtf8Path(layout.activeSettingsDir)));
    }
    if (!layout.activeDatabaseDir.empty()) {
        const fs::path databaseDir(WideToUtf8Path(layout.activeDatabaseDir));
        // Create the layout's cache directory along with its database parent.
        EnsureDirectory(databaseDir / "Cache");
    }
    g_layoutCached = layout;
    return layout;
}

void ResetLayoutCacheForTests() { g_layoutCached.reset(); }

std::wstring LegacyAuroDbFilePath() {
    // The Auro/Aris databases are a Windows migration source only.
    return {};
}

std::vector<std::string> ProtectedDataRootsUtf8() {
    const Roots roots = ResolveRoots();
    std::vector<std::string> out;
    const std::wstring database = CanonicalDatabaseDir(roots);
    if (!database.empty()) out.push_back(WideToUtf8Path(database));
    const std::wstring settings = CanonicalSettingsDir(roots);
    if (!settings.empty()) out.push_back(WideToUtf8Path(settings));
    return out;
}

std::string JoinExeFileUtf8(const std::string& exeDir, const char* fileName) {
    if (!fileName) return {};
    std::string dir = exeDir;
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    if (dir.empty()) return fileName;
    return dir + "/" + fileName;
}

ThesaurusFile EnsureThesaurusFileUtf8(const std::string& exeDirUtf8) {
    if (g_thesaurusCached.has_value()) return *g_thesaurusCached;
    ThesaurusFile out;
    const fs::path exeDir = fs::path(exeDirUtf8);
    const fs::path canonical = exeDir / CanonicalThesaurusFileName();
    const fs::path legacyAris = exeDir / LegacyArisThesaurusFileName();
    const fs::path legacyAuro = exeDir / LegacyAuroThesaurusFileName();
    const fs::path marker = exeDir / ThesaurusMigrationMarkerFileName();
    out.canonicalPath = canonical.wstring();
    const auto finish = [&](LayoutKind kind, const fs::path& active, bool readOnly, const char* notice) {
        out.kind = kind;
        out.activePath = active.wstring();
        out.readOnly = readOnly;
        out.noticeUtf8 = notice ? notice : "";
        g_thesaurusCached = out;
        return out;
    };
    if (IsFile(marker) && UsableThesaurusFile(canonical)) {
        return finish(LayoutKind::Migrated, canonical, false, "");
    }
    if (UsableThesaurusFile(canonical)) {
        return finish(LayoutKind::FreshInstall, canonical, false, "");
    }
    fs::path source;
    if (IsFile(legacyAris) && FileSize(legacyAris) > 0) {
        source = legacyAris;
    } else if (IsFile(legacyAuro) && FileSize(legacyAuro) > 0) {
        source = legacyAuro;
    }
    if (source.empty()) return finish(LayoutKind::FreshInstall, canonical, false, "");
    if (IsFile(canonical) && !UsableThesaurusFile(canonical)) {
        std::error_code removeError;
        fs::remove(canonical, removeError);
    }
    std::error_code copyError;
    fs::copy_file(source, canonical, fs::copy_options::overwrite_existing, copyError);
    if (!copyError) {
        std::ofstream markerOut(marker, std::ios::binary | std::ios::trunc);
        if (markerOut) markerOut << "harken-thesaurus-migrated" << '\n';
        if (UsableThesaurusFile(canonical)) {
            return finish(LayoutKind::Migrated, canonical, false, "copied-old-thesaurus");
        }
    }
    return finish(LayoutKind::FallbackLegacy, source, true, "fallback-old-thesaurus");
}

void ResetThesaurusCacheForTests() { g_thesaurusCached.reset(); }

}  // namespace Platform::HarkenUserData

#endif  // !_WIN32
