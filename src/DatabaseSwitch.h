#pragma once

// 切换资料库：主线程先释放旧库的界面状态和 GPU 资源，后台线程关旧库、开新库，打开后再恢复各工作线程。
// 只在 UI 线程调用。每帧取回结果的 PumpDatabaseSwitchIfPending、启动时选库和退出前等待等入口声明在 WindowsMain.h。

#include <functional>
#include <string>

struct AppState;

// 开始切换，返回 true 表示后台已经开始；没开始时原因写进 outImmediateError，并弹提示。
// 信息面板有没保存的修改时会先问用户，此时返回 false；用户选完再继续，结果通过 afterDeferredStart 告知
bool SwitchDatabase(AppState& state,
                    const std::string& newDbPathUtf8,
                    bool allowCreate = false,
                    std::string* outImmediateError = nullptr,
                    int initialWaveformCacheMode = -1,
                    bool overwriteExisting = false,
                    std::function<void(bool, const std::string&)> afterDeferredStart = {},
                    bool deferUcsStartupRepair = false);

// 打开库之后调用：小波形还是旧格式时标记为待重建
void SyncAdaptiveMiniWaveformFormatUpgradeStateOnOpen(AppState& state);
