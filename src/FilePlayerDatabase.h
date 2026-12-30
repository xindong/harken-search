#pragma once

// 从资源管理器直接打开一个音频文件时，数据库先不挂载：后台预热，等用户真正要搜索时再打开。
// 只在 UI 线程调用；预热在后台线程以只读方式进行。

struct AppState;

// 开始后台预热，已经开始过就直接返回
void StartFilePlayerDeferredDbWarmup(AppState& state);

// 预热结束时写一条诊断日志，每帧调用
void PumpFilePlayerDeferredDbWarmupLog();

// 打开数据库并恢复各工作线程，返回数据库是否可用；失败时弹提示。fullPreheat 会多做一次整库预热
bool MountFilePlayerDatabaseForInteractiveRefresh(AppState& state, bool fullPreheat);
