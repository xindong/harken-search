#pragma once

// 结果表的列：旧列布局迁移、右键选列菜单，以及按列排序。SortResults 声明在 UIRenderer.h。
// 都要在 ImGui 帧内调用。

#include "imgui.h"

struct ImGuiTable;

static constexpr int kResultsCoverColumnIndex = 17;
static constexpr int kResultsLegacyColumnCount = kResultsCoverColumnIndex + 4;
static constexpr int kResultsNewMetadataColumnCount = 2;
// Audition heat is a real results-table column. It is registered after every
// older column so all existing physical column indices keep their meaning.
static constexpr int kResultsHeatColumnCount = 1;
static constexpr int kResultsTailColumnCount = kResultsNewMetadataColumnCount + kResultsHeatColumnCount;

// 把旧版本保存的列宽、顺序和显示状态搬到当前列数的布局；没有旧布局或已是新布局时什么都不做。
// 都要在 BeginTable 之前调用
void MigrateResultsColumnSettings(ImGuiID tableId, int totalColumns, int coverColumnCount);
void ImportLegacyResultsColumnSettings(ImGuiID tableId, int totalColumns, int coverColumnCount);

// 表头右键菜单：常用列在前，其余收进“高级”。要在 BeginTable 之后调用
void DrawResultsColumnSelector(ImGuiTable* table, int legacyColumnCount);
