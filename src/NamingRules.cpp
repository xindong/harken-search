// 音效命名规则：校验“[中文描述] 英文原名”，据此预览文件夹改名，以及列表里显示的文件名。
// 函数体从 main.cpp 原样搬来；入口说明见 NamingRules.h。

#include "NamingRules.h"

#include "AppState.h"
#include "FileBrowser.h"
#include "Localization.h"
#include "MainPathText.h"
#include "Utils.h"
#include "platform/filesystem.h"
#include "platform/text_encoding.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
static std::string SanitizeWindowsName(std::string name) {
    const std::string invalid = "<>:\"/\\|?*";
    for (char& c : name) {
        if (invalid.find(c) != std::string::npos) c = '_';
    }
    name = TrimCopy(name);
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty()) name = "_";
    return name;
}
#endif

// Naming Convention Validation (from batch processing tool)
// Format: [中文描述] 英文原名

struct NamingInfo {
    bool isValid = false;            // Follows the naming convention
    std::string chineseDesc;         // Chinese description in brackets
    std::string englishName;         // English original name
    std::string errorMessage;        // Why it's invalid
};

// Check if a character is Chinese (CJK range)
bool IsChineseChar(wchar_t c) {
    return (c >= 0x4E00 && c <= 0x9FFF) ||   // CJK Unified Ideographs
           (c >= 0x3400 && c <= 0x4DBF) ||   // CJK Unified Ideographs Extension A
           (c >= 0x20000 && c <= 0x2A6DF);   // CJK Unified Ideographs Extension B
}

// Validate file naming convention: [中文描述] 英文原名
NamingInfo ValidateNamingConvention(const std::string& fileName) {
    NamingInfo info;

    // Remove extension for validation
    std::string name = fileName;
    size_t dotPos = name.rfind('.');
    if (dotPos != std::string::npos) {
        name = name.substr(0, dotPos);
    }

    if (name.empty()) {
        info.errorMessage = L(FolderVal_EmptyName);
        return info;
    }

    // Check if starts with '['
    if (name[0] != '[') {
        info.errorMessage = L(FolderVal_NoBracketOpen);
        return info;
    }

    // Find closing bracket
    size_t closeBracket = name.find(']');
    if (closeBracket == std::string::npos) {
        info.errorMessage = L(FolderVal_NoBracketClose);
        return info;
    }

    // Extract Chinese description
    std::string chineseDesc = name.substr(1, closeBracket - 1);
    if (chineseDesc.empty()) {
        info.errorMessage = L(FolderVal_BracketEmpty);
        return info;
    }

    // Check if Chinese description contains Chinese characters
    const std::wstring wChineseDesc = Platform::TextEncoding::Utf8ToWidePermissive(chineseDesc);
    bool hasChinese = false;
    for (wchar_t c : wChineseDesc) {
        if (IsChineseChar(c)) {
            hasChinese = true;
            break;
        }
    }
    if (!hasChinese) {
        info.errorMessage = L(FolderVal_NoChinese);
        return info;
    }

    // Check for space after bracket
    if (closeBracket + 1 >= name.length()) {
        info.errorMessage = L(FolderVal_NoEnglish);
        return info;
    }
    if (name[closeBracket + 1] != ' ') {
        info.errorMessage = L(FolderVal_NoSpaceAfter);
        return info;
    }

    // Extract English name
    std::string englishName = name.substr(closeBracket + 2);
    if (englishName.empty()) {
        info.errorMessage = L(FolderVal_EnglishEmpty);
        return info;
    }

    info.isValid = true;
    info.chineseDesc = chineseDesc;
    info.englishName = englishName;
    return info;
}

static std::string GuessFolderNameByNamingTag(const fs::path& folder, bool scanRecursive, bool mostCommon) {
    std::unordered_map<std::string, int> freq;
    int checkedFiles = 0;

    auto handleFile = [&](const fs::path& p) {
        std::string ext = PathToUtf8Main(p.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (!FileBrowser::isAudioFile(ext)) return;

        std::string name = PathToUtf8Main(p.filename());
        NamingInfo ni = ValidateNamingConvention(name);
        if (ni.isValid && !ni.chineseDesc.empty()) {
            freq[ni.chineseDesc]++;
            checkedFiles++;
        }
    };

    try {
        Platform::FileSystem::DirectoryIterator iterator;
        if (!iterator.Open(PathToUtf8Main(folder), scanRecursive, false)) return "";
        Platform::FileSystem::DirectoryEntry entry;
        while (true) {
            const auto status = iterator.Next(entry);
            if (status == Platform::FileSystem::DirectoryReadStatus::End) break;
            if (status == Platform::FileSystem::DirectoryReadStatus::Error) return "";
            if (!entry.isRegularFile) continue;
            handleFile(Utf8ToPathMain(entry.pathUtf8));
            if (checkedFiles >= 400) break; // cap for speed
        }
    } catch (...) {
        return "";
    }

    if (freq.empty()) return "";
    if (!mostCommon) {
        // "first" mode: not tracked; approximate by returning any max=1? We'll pick the most common anyway
        // to keep deterministic behavior.
    }

    std::string best;
    int bestCount = -1;
    for (const auto& kv : freq) {
        if (kv.second > bestCount) {
            bestCount = kv.second;
            best = kv.first;
        }
    }
    return best;
}

void BuildFolderRenamePreview(AppState& state) {
    state.folderRenamePreview.clear();
    state.folderRenameLog.clear();

    std::string rootUtf8 = state.folderRenameRoot;
    rootUtf8 = TrimCopy(rootUtf8);
    if (rootUtf8.empty()) {
        state.folderRenameLog = L(FolderExec_SelectRoot);
        return;
    }

    if (Platform::FileSystem::ProbePath(rootUtf8) !=
            Platform::FileSystem::PathStatus::Present ||
        !Platform::FileSystem::IsDirectory(rootUtf8)) {
        state.folderRenameLog = L(FolderExec_InvalidRoot);
        return;
    }

    std::vector<fs::path> folders;
    Platform::FileSystem::DirectoryIterator iterator;
    if (!iterator.Open(rootUtf8, state.folderRenameRecursiveFolders, false)) {
        state.folderRenameLog = L(FolderExec_ScanFailed);
        return;
    }
    for (;;) {
        Platform::FileSystem::DirectoryEntry entry;
        const auto status = iterator.Next(entry);
        if (status == Platform::FileSystem::DirectoryReadStatus::End) break;
        if (status == Platform::FileSystem::DirectoryReadStatus::Error) {
            state.folderRenameLog = L(FolderExec_ScanFailed);
            return;
        }
        if (!entry.isDirectory) continue;
        folders.push_back(Utf8ToPathMain(entry.pathUtf8));
    }

    // conflict detection: (parent,newName)->count
    std::unordered_map<std::string, int> newKeyCount;

    for (const auto& folder : folders) {
        FolderRenameOp op;
        op.oldPathUtf8 = PathToUtf8Main(folder);
        op.oldName = PathToUtf8Main(folder.filename());

        std::string guessed = GuessFolderNameByNamingTag(folder, state.folderRenameScanRecursive, state.folderRenameRule == 0);
        if (!guessed.empty()) {
            guessed = SanitizeWindowsName(guessed);
        }

        if (guessed.empty() || guessed == op.oldName) {
            op.status = L(FolderExec_Skip);
            op.willRename = false;
            state.folderRenamePreview.push_back(op);
            continue;
        }

        fs::path newPath = folder.parent_path() / Utf8ToPathMain(guessed);
        op.newName = guessed;
        op.newPathUtf8 = PathToUtf8Main(newPath);
        op.willRename = true;

        // Check conflicts on disk
        if (Platform::FileSystem::Exists(PathToUtf8Main(newPath))) {
            op.status = L(FolderExec_ConflictExists);
            op.willRename = false;
        } else {
            // Check conflicts within plan
            std::string key = PathToUtf8Main(folder.parent_path()) + "|" + guessed;
            newKeyCount[key]++;
            if (newKeyCount[key] > 1) {
                op.status = L(FolderExec_ConflictDuplicate);
                op.willRename = false;
            } else {
                op.status = u8"OK";
            }
        }

        state.folderRenamePreview.push_back(op);
    }

    int okCount = 0, skipCount = 0, conflictCount = 0;
    for (const auto& op : state.folderRenamePreview) {
        if (op.status == u8"OK") okCount++;
        else if (op.status == L(FolderExec_Skip)) skipCount++;
        else conflictCount++;
    }
    char buf[256];
    snprintf(buf, sizeof(buf), L(FolderExec_PreviewDone), okCount, skipCount, conflictCount);
    state.folderRenameLog = buf;
}

// Helper: Remove file extension from filename
static std::string RemoveFileExtension(const std::string& filename) {
    size_t lastDot = filename.rfind('.');
    if (lastDot != std::string::npos && lastDot > 0) {
        return filename.substr(0, lastDot);
    }
    return filename;
}

// Helper: Get display filename (with or without extension based on settings)
std::string GetDisplayFilename(const std::string& filename, bool showExtension) {
    return showExtension ? filename : RemoveFileExtension(filename);
}
