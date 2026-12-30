// 文件浏览列表：搜索词匹配、排序（条目多时分帧进行），以及元数据还没读到时的占位文字。
// 函数体从 main.cpp 原样搬来；入口说明见 BrowserFileList.h。

#include "BrowserFileList.h"

#include "AppState.h"
#include "BuildConfig.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "FileBrowser.h"
#include "Utils.h"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

std::string ToLowerCopySimple(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

static bool IsParentEntry(const FileEntry& entry) {
    return entry.isDirectory && entry.name == "..";
}

void DrawBrowserMetadataFallback(
    const AppState& state,
    const std::string& filePath,
    const ImVec4& textColor) {
    const auto stateIt = state.browserMetaLoadStates.find(filePath);
    const bool loading = stateIt != state.browserMetaLoadStates.end() &&
        stateIt->second == AppState::BrowserMetadataLoadState::Loading;
    ImGui::PushStyleColor(ImGuiCol_Text, textColor);
    ImGui::TextUnformatted(loading ? "..." : "-");
    ImGui::PopStyleColor();
}

static int CompareFileEntries(const AppState& state, const FileEntry& a, const FileEntry& b, SortColumn column) {
    if (IsParentEntry(a) != IsParentEntry(b)) return IsParentEntry(a) ? -1 : 1;
    if (a.isDirectory != b.isDirectory) return a.isDirectory ? -1 : 1;

    const std::string lowerNameA = ToLowerCopySimple(a.name);
    const std::string lowerNameB = ToLowerCopySimple(b.name);
    const AudioRecord* metaA = nullptr;
    const AudioRecord* metaB = nullptr;
    if (!a.isDirectory) {
        auto itA = state.browserMetaCache.find(a.fullPath);
        if (itA != state.browserMetaCache.end()) metaA = &itA->second;
        auto itB = state.browserMetaCache.find(b.fullPath);
        if (itB != state.browserMetaCache.end()) metaB = &itB->second;
    }
    int cmp = 0;
    switch (column) {
        case SortColumn::FileName:
            cmp = CompareNaturalUtf8(lowerNameA, lowerNameB);
            break;
        case SortColumn::Format:
            cmp = ToLowerCopySimple(a.extension).compare(ToLowerCopySimple(b.extension));
            break;
        case SortColumn::Size:
            cmp = (a.fileSize < b.fileSize) ? -1 : (a.fileSize > b.fileSize) ? 1 : 0;
            break;
        case SortColumn::Keywords: {
            const std::string empty;
            const std::string& kwA = metaA ? metaA->keywords : empty;
            const std::string& kwB = metaB ? metaB->keywords : empty;
            cmp = kwA.compare(kwB);
            break;
        }
        default:
            cmp = CompareNaturalUtf8(lowerNameA, lowerNameB);
            break;
    }
    if (cmp == 0) {
        cmp = lowerNameA.compare(lowerNameB);
    }
    return cmp;
}

// Split a browser search query into lowercased terms (space-separated).
std::vector<std::string> SplitBrowserQuery(const std::string& raw) {
    std::vector<std::string> terms;
    std::string cur;
    for (char c : raw) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) { terms.push_back(cur); cur.clear(); }
        } else {
            cur += (char)std::tolower((unsigned char)c);
        }
    }
    if (!cur.empty()) terms.push_back(cur);
    return terms;
}

// Returns true if all terms appear in nameLower or relPathLower (case already lowered).
bool BrowserEntryMatchesQuery(
    const std::string& nameLower,
    const std::string& relPathLower,
    const std::vector<std::string>& terms)
{
    for (const auto& term : terms) {
        if (nameLower.find(term) == std::string::npos &&
            relPathLower.find(term) == std::string::npos)
            return false;
    }
    return true;
}

uint64_t BrowserFilterKey(const AppState& state,
                                const std::vector<FileEntry>& entries,
                                const std::vector<std::string>& terms) {
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    mix((uint64_t)(uintptr_t)entries.data());
    mix((uint64_t)entries.size());
    for (const unsigned char ch : state.fileBrowser.getCurrentPath()) mix(ch);
    mix((uint64_t)state.browserSortColumn);
    mix(state.browserSortAscending ? 1ull : 0ull);
    for (const auto& term : terms) {
        for (const unsigned char ch : term) mix(ch);
        mix(0);
    }
    return hash;
}

void RebuildBrowserSortedIndices(AppState& state, const std::vector<FileEntry>& entries) {
    if (state.browserSortPath != state.fileBrowser.getCurrentPath()) {
        state.browserSelectedIndicesSet.clear();
        state.browserLastClickedIndex = -1;
    }
    int count = (int)entries.size();
    state.browserSortedIndices.resize(count);
    for (int i = 0; i < count; i++) state.browserSortedIndices[i] = i;

    std::sort(state.browserSortedIndices.begin(), state.browserSortedIndices.end(),
              [&](int ia, int ib) {
        const FileEntry& a = entries[ia];
        const FileEntry& b = entries[ib];
        int cmp = CompareFileEntries(state, a, b, state.browserSortColumn);
        if (cmp == 0) return ia < ib;
        return state.browserSortAscending ? (cmp < 0) : (cmp > 0);
    });

    state.browserSortEntryCount = count;
    state.browserSortPath = state.fileBrowser.getCurrentPath();
    // The sorted order changed, so any cached filtered rows are stale.
    state.browserFilteredRowsKey = 0;
}

static constexpr size_t kBrowserSortBlockSize = 2048;

// Large roots are sorted in frame-budgeted blocks, then merged across frames.
// This keeps the first H:\ load from blocking the UI for seconds.
void BeginBrowserSortJob(AppState& state, const std::vector<FileEntry>& entries) {
    auto& job = state.browserSortJob;
    job.active = true;
    job.indices.resize(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) job.indices[i] = (int)i;
    job.scratch.assign(entries.size(), 0);
    job.blockSorted = 0;
    job.mergeWidth = 0;
    job.mergePos = 0;
    job.startedMs = (uint64_t)(ImGui::GetTime() * 1000.0);
    job.pumps = 0;
    job.sortColumn = (int)state.browserSortColumn;
    job.sortAscending = state.browserSortAscending;
}

bool PumpBrowserSortJob(AppState& state, const std::vector<FileEntry>& entries) {
    auto& job = state.browserSortJob;
    if (!job.active) return true;
    if (job.indices.size() != entries.size()) {
        job.active = false;
        state.browserSortEntryCount = -1;
        return false;
    }
    ++job.pumps;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
    const auto cmp = [&](int ia, int ib) {
        const FileEntry& a = entries[(size_t)ia];
        const FileEntry& b = entries[(size_t)ib];
        const int result = CompareFileEntries(state, a, b, state.browserSortColumn);
        if (result == 0) return ia < ib;
        return state.browserSortAscending ? (result < 0) : (result > 0);
    };
    const size_t count = job.indices.size();
    while (job.blockSorted < count) {
        const size_t end = std::min(job.blockSorted + kBrowserSortBlockSize, count);
        std::sort(job.indices.begin() + (ptrdiff_t)job.blockSorted,
                  job.indices.begin() + (ptrdiff_t)end, cmp);
        job.blockSorted = end;
        if (std::chrono::steady_clock::now() >= deadline) return false;
    }
    if (job.mergeWidth == 0) job.mergeWidth = kBrowserSortBlockSize;
    while (job.mergeWidth < count) {
        const size_t width = job.mergeWidth;
        bool sliced = false;
        while (job.mergePos < count) {
            const size_t left = job.mergePos;
            const size_t mid = std::min(left + width, count);
            const size_t right = std::min(left + 2 * width, count);
            std::merge(job.indices.begin() + (ptrdiff_t)left,
                       job.indices.begin() + (ptrdiff_t)mid,
                       job.indices.begin() + (ptrdiff_t)mid,
                       job.indices.begin() + (ptrdiff_t)right,
                       job.scratch.begin() + (ptrdiff_t)left, cmp);
            job.mergePos = right;
            if (std::chrono::steady_clock::now() >= deadline) {
                sliced = true;
                break;
            }
        }
        if (sliced) return false;
        std::swap(job.indices, job.scratch);
        job.mergeWidth = width * 2;
        job.mergePos = 0;
    }
    state.browserSortedIndices = std::move(job.indices);
    state.browserSortEntryCount = (int)state.browserSortedIndices.size();
    state.browserSortPath = state.fileBrowser.getCurrentPath();
    state.browserFilteredRowsKey = 0;
    job.active = false;
    if (job.sortColumn != (int)state.browserSortColumn ||
        job.sortAscending != state.browserSortAscending) {
        state.browserSortEntryCount = -1;  // sorting changed while building
    }
#if AURA_BUILD_DIAGNOSTICS
    DiagnosticsLogger::instance().logPerformance(
        "TabSwitch", "BrowserSortBuild",
        std::max(0.0, ImGui::GetTime() * 1000.0 - (double)job.startedMs));
#endif
    return true;
}
