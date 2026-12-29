#pragma once

// 补波形的控制逻辑：开始全量或增量重建、空闲时自动补素材、小波形格式升级。
// 全部只在 UI 线程调用，不保存传入的 AppState。
// 两个状态变量定义在 WaveformRebuildJobs.cpp，逐帧推进（PumpWaveformRebuild 等）也在那里。

#include "SelectedWaveformRebuildWorkflow.h"
#include "WaveformRebuildRuntimeState.h"

#include <chrono>
#include <cstdint>

struct AppState;

extern aura::waveform_rebuild::WaveformRebuildRuntimeState g_waveformRebuildRuntimeState;
extern aura::waveform_rebuild::SelectedWaveformRebuildWorkflow g_selectedWaveformRebuildWorkflow;

// knownMiniCount 小于 0 时现查缺多少小波形
void StartIncrementalWaveformRebuild(AppState& state, int64_t knownMiniCount = -1);
bool StartFullWaveformRebuild(AppState& state);
void MaybeStartAdaptiveMiniWaveformFormatUpgrade(AppState& state);

// 空闲时自动补素材：每帧先判断用户有没有操作，再推进一步
bool DetectHarkenSearchUserInteractionForIdleAssetBackfill();
void PumpIdleAssetBackfill(AppState& state, bool userInteraction);
void ScheduleNextIdleAssetBackfillCheck(
    AppState& state,
    std::chrono::steady_clock::time_point now);
