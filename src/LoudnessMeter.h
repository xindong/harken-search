#pragma once

// 响度表。只在 UI 线程的 ImGui 帧内调用。

#include "AppState.h"

// peaks、rms、holds 各 numChannels 个，线性幅度；最多画 64 声道。
// 声道标签按 layout 选，窄的时候自动省掉读数
void DrawLoudnessMeter(const float* peaks, const float* rms, const float* holds,
                       int numChannels, float width, float height, float volume = 1.0f,
                       MeterChannelLayout layout = MeterChannelLayout::SMPTE);
