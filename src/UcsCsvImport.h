#pragma once

// 从 CSV 导入 UCS 分类信息。选好文件后置 state.showUcsCsvImportConfirm，这里负责确认、写入和显示结果。
// 只在 UI 线程的 ImGui 帧内调用，两个弹窗都每帧调用。

struct AppState;

void DrawUcsCsvImportConfirmPopup(AppState& state);
void DrawUcsCsvWriteResultPopup(AppState& state);
