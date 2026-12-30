#pragma once

// 扫描后首屏是否已经可用（主波形、小波形、封面），整次扫描是否真正结束，以及对应的提示。
// MarkScanReadyToWorkCoversSatisfied 声明在 WindowsMain.h。

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

class Database;
struct AppState;

// 当前文件在 folderPathScope 之下时返回它的路径，否则为空
std::string GetReadyToWorkCurrentMainWavePath(const AppState& state,
                                                     const std::string& folderPathScope);
bool HasUsableReadyToWorkMainWaveform(const AppState& state,
                                             const std::string& expectedPath);

// 下面几个每帧或状态变化时在 UI 线程调用，更新 AppState 里的扫描就绪和完成状态
void RecomputeScanReadyToWorkCoverPending(AppState& state);
void PumpScanReadyToWorkFirstScreenCovers(AppState& state);
void RefreshScanReadyToWorkState(AppState& state);
void RefreshScanCompletionState(AppState& state);
bool ScanReadyToWorkPendingAny(const AppState& state);
bool ScanCompletionPendingAny(const AppState& state);
std::string BuildScanCompletionPendingLabel(const AppState& state);

// 状态栏里的扫描转圈
bool ScanActivityIndicatorVisible(const AppState& state);
void DrawScanActivityIndicator(const AppState& state, float statusTextHeight);

// 在扫描线程里等补波形任务做完，会阻塞，不能在 UI 线程调用。取消、换代或超过 maxWaitMs 时返回 false；
// maxWaitMs 为负表示不限时。WindowsMain.cpp 里有一个同名的静态函数，两者互不影响
bool WaitForScanWaveformBackfillCompletion(AppState& state,
                                                  Database& scanDb,
                                                  uint64_t scanGeneration,
                                                  const std::shared_ptr<std::atomic<bool>>& scanCancelToken,
                                                  int scanTotal,
                                                  const std::string& folderPathScope = {},
                                                  int64_t maxWaitMs = -1);
