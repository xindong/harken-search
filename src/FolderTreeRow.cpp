// 文件夹树的行：名称匹配、行高和缩进的计算、箭头/图标/文字和底色的绘制。
// 函数体从 main.cpp 原样搬来；入口说明见 FolderTreeRow.h。

#include "FolderTreeRow.h"

#include "AppState.h"
#include "DatabaseFolderRowInput.h"
#include "HugeFolderIcons.h"
#include "Theme.h"
#include "Utils.h"
#include "ui/TextInk.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

// Helper: check if folder name matches search (case-insensitive)

// 模糊搜索：子串匹配 + 拼音首字母匹配（与主搜索能力同步）

bool FolderMatchesSearch(const std::string& folderName, const std::string& searchLower) {
    if (searchLower.empty()) return true;
    if (folderName.length() < searchLower.length()) return false;

    // 1. 直接子串匹配（零分配，大多数情况在此命中）
    auto it = std::search(
        folderName.begin(), folderName.end(),
        searchLower.begin(), searchLower.end(),
        [](unsigned char ch1, unsigned char ch2) { return std::tolower(ch1) == ch2; }
    );
    if (it != folderName.end()) return true;

    // 2. 拼音首字母匹配：仅对纯 ASCII token 启用
    //    避免中文搜索词「怪」经 GetPinyinInitials 变成 "g" 后误匹配所有 g 开头的文件夹
    bool asciiOnly = true;
    for (unsigned char c : searchLower) {
        if (c > 127) { asciiOnly = false; break; }
    }
    if (asciiOnly) {
        std::string pinyin = GetPinyinInitials(folderName);
        if (pinyin.length() >= searchLower.length()) {
            // pinyin 和 searchLower 均为小写，直接字节比较
            auto it2 = std::search(pinyin.begin(), pinyin.end(),
                                   searchLower.begin(), searchLower.end());
            if (it2 != pinyin.end()) return true;
        }
    }

    return false;
}

// 文件夹完整路径子串匹配（与主搜索 trigram 能力对齐）。
// 让深层文件夹（name 本身不含关键字但 path 含）也能直接命中，不依赖祖先回传。
// 例：搜 "bbc" 时 "Sound Ideas BBC/B-Series/B30017_Gun Shots/" 下面任一节点都应命中。
// 拼音首字母仅对 basename 应用（全路径拼音过长会引入误匹配）。
bool FolderPathMatchesSearch(const std::string& folderPath, const std::string& searchLower) {
    if (searchLower.empty()) return true;
    if (folderPath.length() < searchLower.length()) return false;

    // 1. 整路径子串匹配（case-insensitive）
    auto it = std::search(
        folderPath.begin(), folderPath.end(),
        searchLower.begin(), searchLower.end(),
        [](unsigned char ch1, unsigned char ch2) { return std::tolower(ch1) == ch2; }
    );
    return (it != folderPath.end());
}

FolderTreeRowMetrics MakeFolderTreeRowMetrics(float fontSize) {
    FolderTreeRowMetrics m;
    m.fontSize    = fontSize;
    m.iconWidth   = 17.0f * fontSize / kDefaultReadingFontPx;
    m.rowHeight   = m.iconWidth * (29.5f / 17.0f);
    m.chevronZone = roundf(fontSize * 0.62f);
    m.textGap     = roundf(fontSize * 0.34f);
    m.sideInset   = roundf(fontSize * 0.34f);
    return m;
}

static void DrawFolderTreeChevron(ImDrawList* dl, const ImVec2& center, float halfSize,
                                  float thickness, bool open, ImU32 col) {
    ImVec2 pts[3];
    if (open) {
        pts[0] = ImVec2(center.x - halfSize, center.y - halfSize * 0.55f);
        pts[1] = ImVec2(center.x, center.y + halfSize * 0.62f);
        pts[2] = ImVec2(center.x + halfSize, center.y - halfSize * 0.55f);
    } else {
        pts[0] = ImVec2(center.x - halfSize * 0.55f, center.y - halfSize);
        pts[1] = ImVec2(center.x + halfSize * 0.62f, center.y);
        pts[2] = ImVec2(center.x - halfSize * 0.55f, center.y + halfSize);
    }
    dl->AddPolyline(pts, 3, col, ImDrawFlags_None, thickness);
}

// Shared by every row inside the database folder-tree panel: folder nodes
// (showIcon = true) and text-only rows such as "All files (N)".
void DrawFolderTreeRowModern(ImDrawList* dl,
                                    const FolderTreeRowMetrics& m,
                                    const ImVec2& rowMin, const ImVec2& rowMax,
                                    bool hasChildren, bool nodeOpen, bool showIcon, bool databaseRow,
                                    bool searchFill, ImU32 searchFillCol,
                                    bool stateFill, ImU32 stateFillCol,
                                    ImU32 chevronCol, ImU32 iconCol, ImU32 textCol,
                                    const char* labelBegin, const char* labelEnd,
                                    ImU32 locateFillCol) {
    const float x0 = rowMin.x + m.sideInset;
    const float x1 = rowMax.x - m.sideInset;
    if (x1 <= x0 || !ImGui::IsRectVisible(rowMin, rowMax)) return;

    const float cy = rowMin.y + (rowMax.y - rowMin.y) * 0.5f;
    const float radius = ImClamp(m.fontSize * 0.34f, 4.0f, 8.0f);
    if (searchFill) {
        dl->AddRectFilled(ImVec2(x0, rowMin.y), ImVec2(x1, rowMax.y), searchFillCol, radius);
    }
    if (stateFill) {
        dl->AddRectFilled(ImVec2(x0, rowMin.y), ImVec2(x1, rowMax.y), stateFillCol, radius);
    }
    if (locateFillCol != 0) {
        dl->AddRectFilled(ImVec2(x0, rowMin.y), ImVec2(x1, rowMax.y), locateFillCol, radius);
    }

    const float chevronLeft = x0 + roundf(m.chevronZone * 0.30f);
    if (hasChildren) {
        DrawFolderTreeChevron(dl, ImVec2(chevronLeft + m.chevronZone * 0.36f, cy),
                              m.chevronZone * 0.30f,
                              ImMax(1.0f, roundf(m.fontSize * 0.085f)),
                              nodeOpen, chevronCol);
    }

    float x = chevronLeft + m.chevronZone;
    if (showIcon && databaseRow) {
        HugeFolderIcons::Draw(dl, ImVec2(x + m.iconWidth * 0.5f, cy),
                              18.0f * m.fontSize / kDefaultReadingFontPx, nodeOpen && hasChildren, iconCol);
    } else if (showIcon) {
        constexpr float stroke = 1.7f;
        const float center = x + m.iconWidth * 0.5f;
        const float left = center - (18.0f - stroke) * 0.5f;
        const float right = 2.0f * center - left;
        const bool open = nodeOpen && hasChildren;
        const float hinge = open ? 2.5f : 0.0f;
        const ImVec2 front[] = {
            {left + hinge, cy - 1.0f}, {right, cy - (open ? 2.0f : 1.0f)},
            {right - hinge, cy + 6.0f}, {left, cy + 6.0f}
        };
        const ImVec2 back[] = {
            {left, open ? front[3].y : front[0].y}, {left, cy - 6.0f},
            {left + 5.0f, cy - 6.0f}, {left + 7.0f, cy - 4.0f},
            {right - hinge, cy - 4.0f}, {right - hinge, front[1].y +
                (front[0].y - front[1].y) * hinge / (right - front[0].x)}
        };
        ImVec4 tint = ImGui::ColorConvertU32ToFloat4(iconCol);
        tint.w *= 0.14f;
        dl->AddConvexPolyFilled(front, IM_ARRAYSIZE(front), ImGui::ColorConvertFloat4ToU32(tint));
        dl->AddPolyline(back, IM_ARRAYSIZE(back), iconCol, ImDrawFlags_None, stroke);
        dl->AddPolyline(front, IM_ARRAYSIZE(front), iconCol, ImDrawFlags_Closed, stroke);
    }
    x += m.iconWidth + m.textGap;

    if (labelEnd > labelBegin && x < x1) {
        const ImVec4 clipRect(x, rowMin.y, x1, rowMax.y);
        ImGui::PushFont(nullptr, m.fontSize);
        const auto ink = aura::ui::TextInk::Measure(labelBegin, labelEnd);
        const float mid = ink.visible ? (ink.minY + ink.maxY) * 0.5f : m.fontSize * 0.5f;
        ImGui::PopFont();
        dl->AddText(ImGui::GetFont(), m.fontSize, ImVec2(x, roundf(cy - mid)), textCol,
                    labelBegin, labelEnd, 0.0f, &clipRect);
    }
}

FolderTreeRowColors MakeFolderTreeRowColors(bool isSelected, bool isPending, bool rowHovered,
                                                   bool roseDatabaseRow) {
    const auto& tcs = ThemeColors::current();
    const auto mixColor = [](const ImVec4& a, const ImVec4& b, float t) {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const auto withAlpha = [](const ImVec4& c, float alpha) {
        return ImVec4(c.x, c.y, c.z, alpha);
    };
    const bool isLightTreeTheme = (tcs.filterBrowserBG.x + tcs.filterBrowserBG.y + tcs.filterBrowserBG.z) > 2.15f;
    FolderTreeRowColors c;
    c.search = withAlpha(
        mixColor(tcs.filterBrowserSearchHitText, tcs.filterBrowserBG, isLightTreeTheme ? 0.64f : 0.78f),
        isLightTreeTheme ? 0.34f : 0.26f);
    c.selected = withAlpha(mixColor(tcs.filterBrowserTreeSelection, tcs.filterBrowserBG, 0.60f), 0.28f);
    c.pending = withAlpha(mixColor(tcs.filterBrowserTreeSelection, tcs.filterBrowserBG, 0.52f), 0.22f);
    c.hover = withAlpha(mixColor(tcs.filterBrowserTreeSelection, tcs.filterBrowserBG, 0.78f), 0.14f);
    c.state = roseDatabaseRow && isSelected ? ImColor(223, 160, 183).Value
              : roseDatabaseRow && rowHovered && !isPending ? ImColor(244, 220, 230).Value
              : isSelected ? c.selected
              : isPending  ? c.pending
              : c.hover;
    c.chevron = ImGui::GetColorU32(
        withAlpha(mixColor(tcs.filterBrowserTreeText, tcs.filterBrowserBG, 0.42f), 0.78f));
    c.icon = ImGui::GetColorU32(
        withAlpha(mixColor(tcs.filterBrowserTreeText, tcs.filterBrowserBG, 0.26f), 0.92f));
    return c;
}

// Opens one tree node on the shared row grid. databaseInput keeps the chevron
// zone as the only toggle zone (name clicks select), as in the database tree.
bool TreeNodeFolderRow(const char* label, ImGuiTreeNodeFlags flags,
                              FolderTreeRowMetrics& m, bool databaseInput) {
    const float arrowWidth = m.sideInset + m.chevronZone;
    const float padding = (m.NextHeight() - m.fontSize) * 0.5f;
    if (databaseInput) {
        return DatabaseFolderRowInput::TreeNode(label, flags, arrowWidth, padding);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, padding));
    const bool open = ImGui::TreeNodeEx(label, flags);
    ImGui::PopStyleVar();
    return open;
}
