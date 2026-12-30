// 搜索结果里的文字：文件名换行和命中高亮，以及“为什么搜到它”的提示。
// 函数体从 main.cpp 原样搬来；入口说明见 SearchResultText.h。

#include "SearchResultText.h"

#include "AppState.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "Localization.h"
#include "SearchQuery.h"
#include "SearchTextIndex.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "TooltipHoverDelay.h"
#include "Utils.h"
#include "ui/ResultRowFilenameLayout.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

static void ParseInlineHighlightMarkers(const std::string& s,
                                        std::string& plainText,
                                        std::vector<std::pair<size_t, size_t>>& highlightSpans) {
    plainText.clear();
    highlightSpans.clear();
    if (s.empty()) return;

    const char kStart = (char)1;
    const char kEnd = (char)2;
    bool inHighlight = false;
    size_t spanStart = 0;
    plainText.reserve(s.size());

    for (char c : s) {
        if (c == kStart) {
            if (!inHighlight) {
                spanStart = plainText.size();
                inHighlight = true;
            }
            continue;
        }
        if (c == kEnd) {
            if (inHighlight && plainText.size() > spanStart) {
                highlightSpans.emplace_back(spanStart, plainText.size());
            }
            inHighlight = false;
            continue;
        }
        plainText.push_back(c);
    }

    if (inHighlight && plainText.size() > spanStart) {
        highlightSpans.emplace_back(spanStart, plainText.size());
    }
}

static bool IsWrapBlank(char c) {
    return c == ' ' || c == '\t';
}

// Keep highlighted snippets readable inside wrapped tooltips by rendering them as one
// wrap-aware block instead of multiple SameLine() text items.
static void RenderInlineHighlightedText(const std::string& s, const ImVec4& highlightColor) {
    (void)highlightColor;
    if (s.empty()) return;

    std::string plainSnippet;
    std::vector<std::pair<size_t, size_t>> highlightSpans;
    ParseInlineHighlightMarkers(s, plainSnippet, highlightSpans);
    if (plainSnippet.empty()) return;

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    const ImVec2 startPos = ImGui::GetCursorScreenPos();
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    const ImVec4 baseColor4 = modules.results.text;
    const ImU32 textColor = ImGui::GetColorU32(baseColor4);
    const ImU32 highlightTextColor = textColor;
    const ImVec4 selectionColor = modules.results.selection;
    const ImVec4 highlightBg4 = ImVec4(selectionColor.x, selectionColor.y, selectionColor.z, 0.38f);
    const ImU32 highlightBgColor = ImGui::GetColorU32(highlightBg4);
    const float wrapWidth = (std::max)(ImGui::GetContentRegionAvail().x, fontSize * 8.0f);
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    const float highlightPadX = 2.0f;
    const float highlightPadY = 1.0f;

    const char* textBegin = plainSnippet.c_str();
    const char* textEnd = textBegin + plainSnippet.size();
    const char* lineStart = textBegin;
    float y = startPos.y;
    float maxLineWidth = 0.0f;

    while (lineStart < textEnd) {
        const char* lineEnd = font->CalcWordWrapPosition(fontSize, lineStart, textEnd, wrapWidth);
        if (lineEnd == lineStart) {
            lineEnd = lineStart + 1;
        }

        const size_t lineByteStart = static_cast<size_t>(lineStart - textBegin);
        const size_t lineByteEnd = static_cast<size_t>(lineEnd - textBegin);
        const ImVec2 lineSize = ImGui::CalcTextSize(lineStart, lineEnd, false, wrapWidth);
        maxLineWidth = (std::max)(maxLineWidth, lineSize.x);

        float x = startPos.x;
        size_t cursor = lineByteStart;
        for (const auto& span : highlightSpans) {
            const size_t spanStart = (std::max)(cursor, span.first);
            if (spanStart > lineByteEnd) break;

            const size_t plainEnd = (std::min)(lineByteEnd, span.first);
            if (plainEnd > cursor) {
                const char* segBegin = textBegin + cursor;
                const char* segEnd = textBegin + plainEnd;
                drawList->AddText(font, fontSize, ImVec2(x, y), textColor, segBegin, segEnd);
                x += ImGui::CalcTextSize(segBegin, segEnd).x;
                cursor = plainEnd;
            }

            const size_t hiEnd = (std::min)(lineByteEnd, span.second);
            if (hiEnd > spanStart) {
                const char* hiBegin = textBegin + spanStart;
                const char* hiTextEnd = textBegin + hiEnd;
                const ImVec2 hiSize = ImGui::CalcTextSize(hiBegin, hiTextEnd);
                const ImVec2 hiMin(x - highlightPadX, y - highlightPadY);
                const ImVec2 hiMax(x + hiSize.x + highlightPadX, y + fontSize + highlightPadY);
                drawList->AddRectFilled(hiMin, hiMax, highlightBgColor, 3.0f);
                drawList->AddText(font, fontSize, ImVec2(x, y), highlightTextColor, hiBegin, hiTextEnd);
                x += hiSize.x;
                cursor = hiEnd;
            }
        }

        if (cursor < lineByteEnd) {
            const char* segBegin = textBegin + cursor;
            const char* segEnd = textBegin + lineByteEnd;
            drawList->AddText(font, fontSize, ImVec2(x, y), textColor, segBegin, segEnd);
        }

        y += lineHeight;
        lineStart = lineEnd;
        if (lineStart < textEnd && *lineStart == '\n') {
            ++lineStart;
            continue;
        }
        while (lineStart < textEnd && IsWrapBlank(*lineStart)) {
            ++lineStart;
        }
    }

    ImGui::Dummy(ImVec2(maxLineWidth, (std::max)(lineHeight, y - startPos.y)));
}

static bool FindAsciiCaseInsensitiveSpan(const std::string& text, const std::string& query, size_t& outStart) {
    if (text.empty() || query.empty() || query.size() > text.size()) return false;

    auto isAscii = [](unsigned char c) -> bool {
        return c < 0x80;
    };
    auto lowerAscii = [](unsigned char c) -> unsigned char {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : c;
    };

    for (unsigned char c : query) {
        if (!isAscii(c)) return false;
    }

    const size_t lastStart = text.size() - query.size();
    for (size_t i = 0; i <= lastStart; ++i) {
        bool matched = true;
        for (size_t j = 0; j < query.size(); ++j) {
            const unsigned char textByte = static_cast<unsigned char>(text[i + j]);
            if (!isAscii(textByte) || lowerAscii(textByte) != lowerAscii(static_cast<unsigned char>(query[j]))) {
                matched = false;
                break;
            }
        }
        if (matched) {
            outStart = i;
            return true;
        }
    }
    return false;
}

const char* NextUtf8Codepoint(const char* pos, const char* end) {
    if (pos >= end) return end;
    ++pos;
    while (pos < end && (static_cast<unsigned char>(*pos) & 0xC0) == 0x80) ++pos;
    return pos;
}

static const char* PreviousUtf8Codepoint(const char* begin, const char* pos) {
    if (pos <= begin) return begin;
    --pos;
    while (pos > begin && (static_cast<unsigned char>(*pos) & 0xC0) == 0x80) --pos;
    return pos;
}

void DrawResultRowFilename(const std::string& displayName,
                                  const std::vector<std::pair<size_t, size_t>>& highlightSpans,
                                  const ImVec2& origin,
                                  float availW,
                                  float drawableHeight,
                                  bool wrapFileName) {
    if (displayName.empty()) return;

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    const ImVec4 selectionColor = modules.results.selection;
    const ImU32 highlightBgColor = ImGui::GetColorU32(ImVec4(selectionColor.x, selectionColor.y, selectionColor.z, 0.38f));
    const bool wrap = wrapFileName && availW > 0.0f;
    const float wrapW = wrap
        ? ((availW > 12.0f) ? (availW - 6.0f) : availW)
        : 0.0f;
    // Wrapped draw-list text advances by one font height per line. The result
    // row is already raised to three whole lines when names wrap, so this only
    // bounds names that need more lines than the row can show.
    const float lineAdvance = ImGui::GetTextLineHeight();
    const float highlightPadX = 2.0f;
    const float highlightPadY = 1.0f;
    const int maxLines = wrap
        ? harken::results::ResolveWrappedFilenameLineCount(drawableHeight, lineAdvance)
        : 1;
    const char* const ellipsis = u8"\u2026";
    const float ellipsisWidth = ImGui::CalcTextSize(ellipsis).x;

    drawList->PushClipRect(origin, ImVec2(origin.x + availW, origin.y + drawableHeight), true);

    const char* textBegin = displayName.c_str();
    const char* textEnd = textBegin + displayName.size();
    const char* lineStart = textBegin;
    float y = origin.y;

    for (int lineIndex = 0; lineStart < textEnd && lineIndex < maxLines; ++lineIndex) {
        const bool lastDrawnLine = (lineIndex + 1 == maxLines);
        const char* lineEnd = wrap
            ? font->CalcWordWrapPosition(fontSize, lineStart, textEnd, wrapW)
            : textEnd;
        if (lineEnd <= lineStart) {
            lineEnd = NextUtf8Codepoint(lineStart, textEnd);
        }
        const bool truncated = lastDrawnLine && lineEnd < textEnd;
        if (truncated) {
            // Keep whole glyphs and reserve room for the closing ellipsis.
            while (lineEnd > lineStart &&
                   ImGui::CalcTextSize(lineStart, lineEnd).x + ellipsisWidth > wrapW) {
                lineEnd = PreviousUtf8Codepoint(lineStart, lineEnd);
            }
        }

        const size_t lineByteStart = static_cast<size_t>(lineStart - textBegin);
        const size_t lineByteEnd = static_cast<size_t>(lineEnd - textBegin);
        float x = origin.x;
        size_t cursor = lineByteStart;
        for (const auto& span : highlightSpans) {
            const size_t spanStart = (std::max)(cursor, span.first);
            if (spanStart > lineByteEnd) break;

            const size_t plainEnd = (std::min)(lineByteEnd, span.first);
            if (plainEnd > cursor) {
                const char* segBegin = textBegin + cursor;
                const char* segEnd = textBegin + plainEnd;
                drawList->AddText(font, fontSize, ImVec2(x, y), textColor, segBegin, segEnd);
                x += ImGui::CalcTextSize(segBegin, segEnd).x;
                cursor = plainEnd;
            }

            const size_t hiEnd = (std::min)(lineByteEnd, span.second);
            if (hiEnd > spanStart) {
                const char* hiBegin = textBegin + spanStart;
                const char* hiTextEnd = textBegin + hiEnd;
                const ImVec2 hiSize = ImGui::CalcTextSize(hiBegin, hiTextEnd);
                drawList->AddRectFilled(
                    ImVec2(x - highlightPadX, y - highlightPadY),
                    ImVec2(x + hiSize.x + highlightPadX, y + fontSize + highlightPadY),
                    highlightBgColor,
                    3.0f);
                drawList->AddText(font, fontSize, ImVec2(x, y), textColor, hiBegin, hiTextEnd);
                x += hiSize.x;
                cursor = hiEnd;
            }
        }

        if (cursor < lineByteEnd) {
            const char* segBegin = textBegin + cursor;
            const char* segEnd = textBegin + lineByteEnd;
            drawList->AddText(font, fontSize, ImVec2(x, y), textColor, segBegin, segEnd);
        }

        if (truncated) {
            drawList->AddText(font, fontSize,
                              ImVec2(origin.x + ImGui::CalcTextSize(lineStart, lineEnd).x, y),
                              textColor, ellipsis);
            break;
        }
        if (!wrap) break;

        y += lineAdvance;
        lineStart = lineEnd;
        if (lineStart < textEnd && *lineStart == '\n') {
            ++lineStart;
            continue;
        }
        while (lineStart < textEnd && IsWrapBlank(*lineStart)) {
            ++lineStart;
        }
    }

    drawList->PopClipRect();
}

static const char* GetSearchMatchSourceLabel(SearchMatchSource source) {
    switch (source) {
    case SearchMatchSource::Name: return L(Main_SearchMatchName);
    case SearchMatchSource::Path: return L(Main_SearchMatchPath);
    case SearchMatchSource::Description: return L(Main_SearchMatchDescription);
    case SearchMatchSource::Keywords: return L(Main_SearchMatchKeywords);
    case SearchMatchSource::Metadata: return L(Main_SearchMatchMetadata);
    case SearchMatchSource::FuzzyName: return L(Main_SearchMatchFuzzyName);
    default: return nullptr;
    }
}

std::vector<SearchMetadataFieldMatch> FindOptionalSearchTooltipMatches(
    const AppState& state, const AudioRecord& record) {
    if (state.viewMode != ViewMode::Database || state.searchExactMode || state.lastAppliedSearchText.empty())
        return {};
    return Database::findOptionalMetadataMatches(record, state.lastAppliedSearchText);
}

static const char* GetSearchMetadataFieldLabel(const SearchMetadataFieldMatch& match) {
    if (match.custom) return match.field.c_str();
    if (match.field == "composer") return L(Col_Composer);
    if (match.field == "track_year") return L(Col_Year);
    if (match.field == "bpm") return L(Col_BPM);
    if (match.field == "musical_key") return L(Col_MusicalKey);
    if (match.field == "mood") return L(Col_Mood);
    if (match.field == "designer") return L(MetaLabel_Designer);
    if (match.field == "subcategory") return L(MetaLabel_SubCategory);
    return match.field.c_str();
}

static const std::string* PickFallbackSearchField(const AudioRecord& record) {
    switch (record.matchSource) {
    case SearchMatchSource::Path:
        return !record.filePath.empty() ? &record.filePath : &record.folderPath;
    case SearchMatchSource::Description:
        return &record.description;
    case SearchMatchSource::Keywords:
        return &record.keywords;
    case SearchMatchSource::Metadata:
        if (!record.title.empty()) return &record.title;
        if (!record.artist.empty()) return &record.artist;
        if (!record.album.empty()) return &record.album;
        if (!record.category.empty()) return &record.category;
        return nullptr;
    case SearchMatchSource::Name:
    case SearchMatchSource::FuzzyName:
    case SearchMatchSource::None:
    default:
        if (!record.displayName.empty()) return &record.displayName;
        if (!record.fileName.empty()) return &record.fileName;
        if (!record.filePath.empty()) return &record.filePath;
        return nullptr;
    }
}

static std::string BuildFallbackSearchSnippet(const AudioRecord& record, const std::string& query) {
    const std::string* label = PickFallbackSearchField(record);
    if (!label || label->empty()) return {};

    auto collectTerms = [&](const std::string& rawQuery) {
        std::vector<std::string> terms;
        auto pushUnique = [&](const std::string& term) {
            const std::string trimmed = TrimCopy(term);
            if (trimmed.empty()) return;
            if (std::find(terms.begin(), terms.end(), trimmed) != terms.end()) return;
            terms.push_back(trimmed);
        };

        const std::string normalizedQuery = TrimCopy(rawQuery);
        pushUnique(normalizedQuery);
        for (const SearchQueryChip& chip : BuildSearchQueryChips(normalizedQuery)) {
            bool chipAllowed = false;
            switch (chip.kind) {
            case SearchQueryChipKind::ExcludeKeyword:
            case SearchQueryChipKind::ExcludeField:
                chipAllowed = false;
                break;
            case SearchQueryChipKind::Keyword:
                chipAllowed = true;
                break;
            case SearchQueryChipKind::Field:
                switch (record.matchSource) {
                case SearchMatchSource::Path:
                    chipAllowed = chip.field == "path";
                    break;
                case SearchMatchSource::Description:
                    chipAllowed = chip.field == "desc" || chip.field == "description";
                    break;
                case SearchMatchSource::Keywords:
                    chipAllowed = chip.field == "keywords";
                    break;
                case SearchMatchSource::Name:
                case SearchMatchSource::FuzzyName:
                    chipAllowed = chip.field == "name";
                    break;
                case SearchMatchSource::Metadata:
                    chipAllowed = chip.field == "artist" || chip.field == "album" ||
                                  chip.field == "title" || chip.field == "category" ||
                                  chip.field == "keywords" || chip.field == "tag" ||
                                  chip.field == "tags";
                    break;
                case SearchMatchSource::None:
                default:
                    chipAllowed = false;
                    break;
                }
                break;
            }
            if (chipAllowed) pushUnique(chip.label);
        }
        return terms;
    };

    size_t start = 0;
    size_t end = 0;
    bool matched = false;
    for (const std::string& term : collectTerms(query)) {
        const HarkenSearch::Search::PinyinSpan pinyinSpan = HarkenSearch::Search::FindPinyinSpanUtf8(*label, term);
        if (pinyinSpan.found && pinyinSpan.byteStart < pinyinSpan.byteEnd && pinyinSpan.byteEnd <= label->size()) {
            start = pinyinSpan.byteStart;
            end = pinyinSpan.byteEnd;
            matched = true;
            break;
        }
        if (FindAsciiCaseInsensitiveSpan(*label, term, start)) {
            end = start + term.size();
            matched = true;
            break;
        }
    }
    if (!matched) return {};

    std::string snippet;
    snippet.reserve(label->size() + 2);
    snippet.append(*label, 0, start);
    snippet.push_back((char)1);
    snippet.append(*label, start, end - start);
    snippet.push_back((char)2);
    snippet.append(*label, end, std::string::npos);
    return snippet;
}

bool HasSearchExplainability(const AudioRecord& record, const std::string& query) {
    return GetSearchMatchSourceLabel(record.matchSource) != nullptr ||
           !record.matchSnippet.empty() ||
           !BuildFallbackSearchSnippet(record, query).empty();
}

// Search-hit explainability is operational search feedback, not Guided Mode help.
// Keep it available even when the global help-tooltip switch is off.
bool BeginSearchExplainabilityTooltip() {
    static int s_lastSearchExplainabilityTooltipFrame = -1;
    const int frame = ImGui::GetFrameCount();
    if (s_lastSearchExplainabilityTooltipFrame == frame)
        return false;
    if (!HarkenSearch::BeginTooltipUngated())
        return false;
    s_lastSearchExplainabilityTooltipFrame = frame;
    return true;
}

bool HasBlockingSearchExplainabilityPopup() {
    if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        return false;

    ImGuiContext& g = *GImGui;
    for (const ImGuiPopupData& popup : g.OpenPopupStack) {
        ImGuiWindow* window = popup.Window;
        if (!window || !window->Name)
            return true;
        if (std::strcmp(window->Name, "##SearchSuggestPopup") == 0)
            continue;
        return true;
    }
    return false;
}

void LogSearchExplainabilityTooltipDiag(const AudioRecord& record,
                                               const std::string& query) {
    const char* sourceLabel = GetSearchMatchSourceLabel(record.matchSource);
    const bool hasSnippet = !record.matchSnippet.empty() ||
                            !BuildFallbackSearchSnippet(record, query).empty();
    DIAG_ACTION_FMT("Search",
                    "ExplainTooltip source=%s hasSnippet=%d guided=%d",
                    sourceLabel ? sourceLabel : "None",
                    hasSnippet ? 1 : 0,
                    g_showGuidedTooltips ? 1 : 0);
}

void RenderSearchExplainability(const AudioRecord& record,
                                       const std::string& query,
                                       const ImVec4& highlightColor,
                                       const std::vector<SearchMetadataFieldMatch>& metadataMatches) {
    const char* sourceLabel = GetSearchMatchSourceLabel(record.matchSource);
    const bool hasMetadataDetails = !metadataMatches.empty();
    const bool hasMetadataSource = record.matchSource == SearchMatchSource::Metadata;
    const std::string snippet = !record.matchSnippet.empty()
        ? record.matchSnippet
        : (hasMetadataSource && hasMetadataDetails ? std::string() : BuildFallbackSearchSnippet(record, query));
    if (sourceLabel) {
        ImGui::TextDisabled("%s", sourceLabel);
    }
    if (!snippet.empty()) {
        RenderInlineHighlightedText(snippet, highlightColor);
    } else if (sourceLabel && !(hasMetadataSource && hasMetadataDetails)) {
        ImGui::TextDisabled("%s", L(Main_NoSnippetText));
    }
    if (hasMetadataDetails && !hasMetadataSource) {
        ImGui::TextDisabled("%s", L(Main_SearchMatchMetadata));
    }
    for (const auto& match : metadataMatches) {
        ImGui::Text("%s: %s", GetSearchMetadataFieldLabel(match), match.value.c_str());
    }
}
