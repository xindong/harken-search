#pragma once

// 波形上的声道独听标记和播放栏的声像旋钮。只在 UI 线程的 ImGui 帧内调用。

#include "imgui.h"

struct AppState;
struct AudioFileInfo;

// 画在波形声道标签位置的独听按钮，返回是否点击
bool WaveformChannelSoloCapsule(const char* id_str,
                                       const char* label,
                                       bool isActive,
                                       const ImVec2& center,
                                       const ImVec2& size,
                                       bool revealChrome,
                                       bool enabled = true,
                                       bool* outHovered = nullptr);

// 第 ch 个声道的标签（L、R、C、LFE……）。超过 8 声道时返回线程内的静态缓冲，下次调用会覆盖
const char* WaveformSoloLaneLabel(int ch, int totalChannels);

// 标签该按几声道来写：优先用文件本身的声道数，而不是当前画出来的条数
int ResolveWaveformSoloSemanticChannels(const AppState& state,
                                               const AudioFileInfo& fileInfo,
                                               int displayChannels,
                                               int channelSolo);

// 声像旋钮：拖动改值，双击或右键归零。返回值是否被改过
bool PanKnob(const char* label, float* v, float v_min, float v_max, const ImVec4& transportSurface,
                    const ImVec2& size_arg, float scale);
