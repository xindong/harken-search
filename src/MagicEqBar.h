#pragma once

// 播放栏里的 Magic EQ 控件。只在 UI 线程调用。

#include "AudioEngine.h"

#include "imgui.h"

// 画一条 EQ 控件并处理拖动。返回 true 表示 settings 被改过；
// saveSettingsNow 在用户松手或选好陡度后置为 true，由调用方保存设置。
bool DrawMagicEQBar(const char* strId, MagicEQSettings& settings, int sampleRate,
                           float width, float eqScale, bool& saveSettingsNow,
                           const ImVec4& transportSurface, bool navyStateContrast);
