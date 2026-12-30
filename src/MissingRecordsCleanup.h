#pragma once

// 清理数据库里磁盘上已经不存在的记录：确认弹窗、弹窗里的条数统计、后台清理。
// 只删记录，不动磁盘文件。只在 UI 线程调用，清理和统计在后台线程跑。
// 切库和退出前要先停掉统计：StopCleanMissingCountProbe 声明在 WindowsMain.h。

struct AppState;

// 确认弹窗，每帧调用。fromMaintenance 表示从“资料库维护”里打开
void RenderCleanMissingConfirmDialog(AppState& state, bool fromMaintenance = false);

// 打开弹窗前调用：在后台数一遍会清掉多少条，结果给弹窗显示
void BeginCleanMissingCountProbe(AppState& state);

// 开始清理，进度走扫描那一套；正在扫描、切库或库是空的时候返回 false
bool StartGlobalMissingRecordsCleanup(AppState& state, bool fromMaintenance = false);

#ifdef __APPLE__
// 正在清理时不能重建封面
bool IsMissingRecordsCleanupActive(const AppState& state);
#endif
