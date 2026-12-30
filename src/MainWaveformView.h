#pragma once

// 主波形视图：波形本体、频谱配色和调色板弹窗、起音点、加载占位。只在 UI 线程的 ImGui 帧内调用。

#include "AudioEngine.h"
#include "WaveformSpectralColor.h"

#include "imgui.h"

#include <string>
#include <vector>

struct AppState;

// 当前主题的波形底色是否偏亮，波形和它周围的控件据此换深浅色
bool IsLightWaveThemeActive();

// 频谱配色：每帧调用，后台分析好之前返回 pending，画法先保持原样。
// 返回的指针指向函数内的缓存，只在当前帧有效
WaveformSpectralColor::Paint CurrentWaveformSpectralPaint(AppState& state,
                                                               const AudioFileInfo& file,
                                                               bool waveformReady);
void SetWaveformSpectralColorMode(AppState& state, bool colored);

// 紧跟在配色按钮后调用：右键、长按或键盘打开调色板
void DrawWaveformPalettePopup(AppState& state);

// 起音点位置（0–1）。按文件缓存；返回的引用在下次调用前有效
const std::vector<float>& GetOrBuildWaveOnsets(const std::string& filePath, const WaveformData& wf);

// 波形还没生成好时画的扫光占位，尺寸和 DrawMainWaveform 一致
void DrawWaveformLoadingPlaceholder(ImVec2 pos, float width, float height);

void DrawMainWaveform(const WaveformData& waveform, float playbackPos, float width, float height,
                             float inPoint = 0.0f, float outPoint = 1.0f,
                             float zoom = 1.0f, double viewCenter = 0.5,  // Double precision for long, highly zoomed timelines.
                             float durationSeconds = 0.0f,
                             WaveformSpectralColor::Paint spectralPaint = {}, bool transparentBg = false,
                             float waveformAlpha = 1.0f, float volumeScale = 1.0f, bool isReversed = false,
                             int waveformStyle = 0, float regionFadeInNorm = 0.0f,
                             float regionFadeOutNorm = 0.0f, float amplitudeFocusBoost = 1.0f);
