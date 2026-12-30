#pragma once

// 文件夹树的行：名称匹配、行高和缩进的计算、箭头/图标/文字和底色的绘制。
// 数据库文件夹树和文件浏览器的目录树共用。只在 UI 线程的 ImGui 帧内调用。

#include "imgui.h"

#include <cmath>
#include <string>

// 名称包含关键字，或拼音首字母包含关键字（只对纯英文关键字）。searchLower 要先转成小写
bool FolderMatchesSearch(const std::string& folderName, const std::string& searchLower);

// 完整路径包含关键字，不查拼音。searchLower 要先转成小写
bool FolderPathMatchesSearch(const std::string& folderPath, const std::string& searchLower);

// --- macOS-style folder-tree rows (REQ-20261118-FOLDER-TREE-SPEC) -----------
// ImGui keeps owning the tree node itself (open/close state, hit testing,
// keyboard navigation). Its label is pushed transparent and the visible row is
// drawn here, so the disclosure chevron, the folder glyph and the label share
// one baseline grid across leaves and branches.
struct FolderTreeRowMetrics {
    float fontSize    = 14.0f;
    float rowHeight   = 26.0f;
    int rowIndex = 0;
    float NextHeight() {
        const float top = roundf(rowIndex * rowHeight);
        return roundf(++rowIndex * rowHeight) - top;
    }
    float chevronZone = 9.0f;
    float iconWidth   = 14.0f;
    float textGap     = 5.0f;
    float sideInset   = 5.0f;
};

FolderTreeRowMetrics MakeFolderTreeRowMetrics(float fontSize);

// 只负责画；命中和展开由 TreeNodeFolderRow 处理。locateFillCol 为 0 时不画定位高亮
void DrawFolderTreeRowModern(ImDrawList* dl,
                             const FolderTreeRowMetrics& m,
                             const ImVec2& rowMin, const ImVec2& rowMax,
                             bool hasChildren, bool nodeOpen, bool showIcon, bool databaseRow,
                             bool searchFill, ImU32 searchFillCol,
                             bool stateFill, ImU32 stateFillCol,
                             ImU32 chevronCol, ImU32 iconCol, ImU32 textCol,
                             const char* labelBegin, const char* labelEnd,
                             ImU32 locateFillCol = 0);

// Thin shared row layer: the database folder tree and the Browser disk/folder
// tree both open their nodes and paint state fills through these helpers, so the
// row height, indent, chevron, hover / selection fill and folder glyph come from
// one implementation. Navigation and data logic stay with each tree.
struct FolderTreeRowColors {
    ImVec4 search;
    ImVec4 selected;
    ImVec4 pending;
    ImVec4 hover;
    ImVec4 state;
    ImU32 chevron;
    ImU32 icon;
};

FolderTreeRowColors MakeFolderTreeRowColors(bool isSelected, bool isPending, bool rowHovered,
                                            bool roseDatabaseRow);

// 会推进 m 的行号；返回节点是否展开，展开时调用方负责 TreePop
bool TreeNodeFolderRow(const char* label, ImGuiTreeNodeFlags flags,
                       FolderTreeRowMetrics& m, bool databaseInput);
