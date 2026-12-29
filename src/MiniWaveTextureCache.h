#pragma once

// 结果列表小波形的纹理缓存和待上传队列。换主题时要清掉旧颜色的纹理，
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

// 结果表的小波形列、响度列当前是否显示；要改用下面的 Set 函数，隐藏小波形列会释放全部纹理
extern bool g_resultsMiniWaveColumnVisible;
extern bool g_resultsMeterColumnsVisible;
void SetResultsMiniWaveColumnVisible(bool visible);
void SetResultsMeterColumnsVisible(bool visible);

// 最近一次滚动或输入的时间（ImGui::GetTime），滚动中会减少上传
extern double g_lastScrollOrInputTime;

// 删掉纹理并把 textureId 清零；封面墙里引用同一纹理的镜像也会一起剔除
void DeleteMiniWaveTexture(GLuint& textureId);

// 是否已有尺寸相近（宽高各差 4 像素以内）的纹理；命中时顺带更新它的最近使用帧
bool HasCompatibleMiniWaveTexture(const std::string& path, int targetW, int targetH, uint64_t frame);

// 不管尺寸，取这个文件现有的纹理先顶着显示；没有时返回 false
bool GetRetainedMiniWaveTexture(const std::string& path, MiniWaveTextureEntry& outTex);

// 有合适的纹理就直接用，没有就生成并上传；本帧预算用完时返回旧纹理或 false。
// bypassFrameBudget 为 true 时不受预算限制
bool EnsureMiniWaveTextureLoaded(const std::string& filePath, const WaveformData& wf, MiniWaveTextureEntry& outTex, int targetW = 220, int targetH = 36, bool bypassFrameBudget = false);

// 每帧调用一次：按滚动状态补传排队的纹理
void ProcessPendingMiniWaveTextures(AppState& state);

// 给可见行和前后各 10 行请求小波形数据，可见行优先
void ScheduleMiniWaveformRequestsForRange(AppState& state, int displayStart, int displayEnd);

// 诊断日志打开时每秒汇总一次命中和上传次数；正式构建里是空函数
void FlushMiniWavePerfDiagnostics();
