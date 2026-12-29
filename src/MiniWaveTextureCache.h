#pragma once

// 结果列表小波形的纹理缓存。定义在 main.cpp；换主题后波形颜色变了，要清掉旧纹理。
// 只在 UI 线程、OpenGL 上下文有效时使用。

#include "AppState.h"

#include <cstdint>
#include <string>
#include <unordered_map>

struct MiniWaveTextureEntry {
    GLuint textureId = 0;
    int width = 0;
    int height = 0;
    uint64_t lastUsedFrame = 0;
    bool hasTexture = false;
};

extern std::unordered_map<std::string, MiniWaveTextureEntry> g_miniWaveTextureCache; // filePath -> texture

// 删掉纹理并把 textureId 清零；封面墙里引用同一纹理的镜像也会一起剔除
void DeleteMiniWaveTexture(GLuint& textureId);
