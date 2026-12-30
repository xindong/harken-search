#pragma once

// 搜索结果里的文字：文件名换行和命中高亮，以及“为什么搜到它”的提示。只在 UI 线程的 ImGui 帧内调用。
// 命中片段用 char(1)、char(2) 标出高亮的起止。

#include "Database.h"
#include "imgui.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

struct AppState;

// 下一个 UTF-8 字符的起点，不越过 end
const char* NextUtf8Codepoint(const char* pos, const char* end);

// 画结果行的文件名。highlightSpans 是 displayName 里的字节区间，要按起点排好序；
// 放不下时末行用省略号收尾，不会切断字符
void DrawResultRowFilename(const std::string& displayName,
                                  const std::vector<std::pair<size_t, size_t>>& highlightSpans,
                                  const ImVec2& origin,
                                  float availW,
                                  float drawableHeight,
                                  bool wrapFileName);

// 命中在作曲、年份等可选字段时，提示里要列出的字段和值
std::vector<SearchMetadataFieldMatch> FindOptionalSearchTooltipMatches(
    const AppState& state, const AudioRecord& record);

// 命中说明的提示框。不受“显示帮助提示”开关影响；每帧最多开一个
bool HasSearchExplainability(const AudioRecord& record, const std::string& query);
bool BeginSearchExplainabilityTooltip();
// 有别的弹窗挡着时不显示（搜索建议弹窗除外）
bool HasBlockingSearchExplainabilityPopup();
void LogSearchExplainabilityTooltipDiag(const AudioRecord& record,
                                               const std::string& query);
void RenderSearchExplainability(const AudioRecord& record,
                                       const std::string& query,
                                       const ImVec4& highlightColor,
                                       const std::vector<SearchMetadataFieldMatch>& metadataMatches);
