#pragma once

// 音效/音乐模式切换，以及工具栏上的列视图预设拨盘。只在 UI 线程调用。
// 切模式只是排队，由两端主循环在一帧结束后调用 ProcessPendingProductModeToggle（声明在 WindowsMain.h）执行。

#include "AppState.h"

// 当前版本能否使用音乐模式
bool CanUseMusicMode();

// 排队切到 newMode；已经是这个模式或当前版本不能用音乐模式时取消排队
void QueueDeferredProductModeChange(AppState& state, ProductMode newMode);

// 立即切到 newMode：清空波形缓存并保存设置。必须在一帧画完之后调用，画到一半切换会触发 ImGui 断言
void ApplyDeferredProductModeChange(AppState& state, ProductMode newMode);

// 画出预设拨盘；换了预设时返回 true
bool RenderPresetDial(AppState& state);
