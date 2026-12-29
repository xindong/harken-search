#pragma once

// 结果列表小波形的纹理缓存和待上传队列。定义在 main.cpp；换主题时要清掉旧颜色的纹理，
// 扫描收尾时要确认首屏的小波形都已就绪。只在 UI 线程、OpenGL 上下文有效时使用。

#include "AppState.h"
#include "MiniWaveformPresentation.h"
#include "MiniWaveformScheduler.h"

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

// 换模式时旧纹理先排进这里，等这一帧画完再删，避免本帧的绘制命令引用已删的纹理
extern MiniWaveformPresentation::DeferredTextureDeletes g_deferredMiniWaveTextureDeletes;

extern MiniWaveformScheduler g_pendingMiniWaveTextureScheduler;
static const size_t kMaxPendingMiniWaveTextures = 500;

// 删掉纹理并把 textureId 清零；封面墙里引用同一纹理的镜像也会一起剔除
void DeleteMiniWaveTexture(GLuint& textureId);

// 是否已有尺寸相近（宽高各差 4 像素以内）的纹理；命中时顺带更新它的最近使用帧
bool HasCompatibleMiniWaveTexture(const std::string& path, int targetW, int targetH, uint64_t frame);
