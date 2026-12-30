#pragma once

// 侧栏筛选的输入控件：带提示的文本框、统一搜索框、UCS 子类筛选。
// 只在 UI 线程的 ImGui 帧内调用，不保存传入的 AppState。
// 艺术家等选择器（DrawSidebarMetadataPickerField）和取值下拉框（DrawSidebarEnumFilter）
// 是模板，留在 main.cpp 跟调用方一起编译。

#include "imgui.h"

#include <cstddef>
#include <functional>
#include <string>

struct AppState;

bool HintAwareInputTextWithHint(
    const char* idLabel,
    const char* hint,
    char* buf, size_t bufSize,
    ImGuiInputTextFlags flags = 0,
    ImGuiInputTextCallback cb = nullptr,
    void* userData = nullptr);

bool DrawUnifiedSearchInput(
    const char* idLabel,
    const char* hint,
    char* buf, size_t bufSize,
    ImGuiInputTextFlags flags = 0,
    float width = 0.0f,
    bool inheritContextColors = false);

// 侧栏文本框配色：停靠和浮动时一致。调用方负责按压入的数量弹出
void PushSidebarMetadataInputColors();

void DrawUcsSubcategoryFilter(AppState& state, const std::string& metadataScope, const std::function<void()>& applyMetaFilters);
