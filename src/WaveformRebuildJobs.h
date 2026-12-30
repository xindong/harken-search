#pragma once

// 补波形的逐帧推进：整库重建、扫描时的补录队列、选中文件和当前文件的重建。
// 何时开始、停止整库重建由 WaveformRebuildControl.h 决定。三个 Pump… 每帧各调用一次，全部只在 UI 线程调用；
// 供宿主转交工作线程结果和退出时收尾的入口声明在 WindowsMain.h。

#include <vector>

struct AppState;
struct AudioRecord;

void PumpWaveformRebuild(AppState& state);
void PumpScanWaveformBackfillQueue(AppState& state);
void PumpSelectedWaveformRebuild(AppState& state);

void RebuildWaveformsForSelected(AppState& state, const std::vector<AudioRecord>& records);

// 重建当前播放文件的主波形；没打开库或没加载文件时什么也不做
void RebuildCurrentFileMainWaveform(AppState& state);

// 按当前重建状态更新提示文字（进行中、完成、失败、已取消）
void ShowCurrentFileWaveformRebuildToast(AppState& state);
