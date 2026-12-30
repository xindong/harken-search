#pragma once

// 批量编辑面板：批量改文件名，按规则批量改标题、描述、关键词、分类。
// 只在 UI 线程的 ImGui 帧内调用，不保存传入的 AppState。
// 生成预览和应用规则的入口声明在 BatchMetadataRuleEditUi.h，实现也在 BatchEditPanel.cpp。

struct AppState;

void DrawBatchEditPanel(AppState& state);
