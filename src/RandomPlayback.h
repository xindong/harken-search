#pragma once

// 随机池里的记录按批显示。随机播放一条（PlayRandomFile）和连续播放（UpdateContinuousPlayback）声明在 WindowsMain.h。
// 随机池由 main.cpp 建好放在 AppState 里，这里只取用。只在 UI 线程调用。

#include <string>

struct AppState;

// 从随机池取下一批填进搜索结果；池子空了就标记全部看过
void LoadRandomSampleBatch(AppState& state);

// 状态栏文字：已显示、总数、剩余
std::string GetRandomSamplingStatus(const AppState& state);
