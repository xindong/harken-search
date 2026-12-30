#pragma once

// 频谱图：后台计算、边算边上传、悬停读数，以及 Magic EQ 选中频段的遮罩。只在 UI 线程的 ImGui 帧内调用。

#include "AppState.h"
#include "AudioEngine.h"
#include "imgui.h"

#include <cstdint>
#include <vector>

// 压暗没选中的频段，并画出上下边界和中心线
void DrawMagicEQSelectionOverlay(ImDrawList* drawList, const ImVec2& rectMin,
                                        const ImVec2& rectMax, float sampleRate,
                                        const MagicEQSettings& settings);

// 鼠标悬停处的十字线和频率读数
void DrawSpectrogramReadoutOverlay(const ImVec2& rectMin,
                                          const ImVec2& rectMax,
                                          float sampleRate);

// 每帧调用：文件、FFT 或显示方式变了就在后台重算，已算好的列边算边上传。
// allowLaunch 为 false 时只收结果，不开新的计算
void PumpSpectrogramAsync(AppState& state, const AudioFileInfo& fileInfo, bool allowLaunch = true);

// 定义在 main.cpp：把 RGBA 像素传到纹理，需要时新建。要求 OpenGL 上下文有效
void UploadSpectrogramTexture(GLuint& texId, int& outWidth, int& outHeight,
                                     const std::vector<uint8_t>& pixels, int texWidth, int texHeight);
