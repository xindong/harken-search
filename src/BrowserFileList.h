#pragma once

// 文件浏览列表：搜索词匹配、排序（条目多时分帧进行），以及元数据还没读到时的占位文字。
// 都在 UI 线程调用；entries 是 state.fileBrowser 当前的条目，排序结果写回 state.browserSortedIndices。

#include <cstdint>
#include <string>
#include <vector>

struct AppState;
struct FileEntry;
struct ImVec4;

// 只转 ASCII 大小写，中文等多字节内容不变
std::string ToLowerCopySimple(std::string s);

// 按空格或制表符拆开搜索词并转小写；每个词都出现在文件名或相对路径里才算匹配
std::vector<std::string> SplitBrowserQuery(const std::string& raw);
bool BrowserEntryMatchesQuery(
    const std::string& nameLower,
    const std::string& relPathLower,
    const std::vector<std::string>& terms);

// 路径、条目、排序方式和搜索词的指纹，变了才需要重新筛选
uint64_t BrowserFilterKey(const AppState& state,
                                const std::vector<FileEntry>& entries,
                                const std::vector<std::string>& terms);

// 条目少时一次排完；条目多时先 Begin，再每帧 Pump，每次约 4 毫秒，排完返回 true
void RebuildBrowserSortedIndices(AppState& state, const std::vector<FileEntry>& entries);
void BeginBrowserSortJob(AppState& state, const std::vector<FileEntry>& entries);
bool PumpBrowserSortJob(AppState& state, const std::vector<FileEntry>& entries);

// 元数据还在读时显示“...”，读不到时显示“-”
void DrawBrowserMetadataFallback(
    const AppState& state,
    const std::string& filePath,
    const ImVec4& textColor);
