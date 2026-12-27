#pragma once
// AudioDragCard — 拖出音效时跟手的波形小卡。
// 单拖显示波形与文件名；多拖在前卡后加两层薄边与总件数。
// 目标接收后，卡片保持原位轻轻下沉再收起；取消或拒收时直接收起。
// 两端共用卡片数据和布局，原生拖放对象仍由各自宿主管理。

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <functional>
#include <string>
#include <vector>

namespace HarkenSearch::AudioDragCard {

inline constexpr float kCardWidth = 168.0f;
inline constexpr float kCardHeight = 59.0f;
inline constexpr float kPaddingX = 8.0f;
inline constexpr float kPaddingTop = 7.0f;
inline constexpr float kPaddingBottom = 6.0f;
inline constexpr float kWaveHeight = 31.0f;
inline constexpr float kCaptionGap = 3.0f;
inline constexpr float kCardRadius = 6.0f;
inline constexpr float kStackFirstX = 4.0f;
inline constexpr float kStackFirstY = 3.0f;
inline constexpr float kStackSecondX = 8.0f;
inline constexpr float kStackSecondY = 6.0f;
inline constexpr float kCursorGap = 14.0f;
inline constexpr int kWaveBars = 76;

inline constexpr std::uint32_t kSurfaceFill = 0xFF192737;
inline constexpr std::uint32_t kSurfaceBorder = 0xFF3C546E;
inline constexpr std::uint32_t kStackFirstFill = 0xFF1B2938;
inline constexpr std::uint32_t kStackFirstBorder = 0xFF3A4E62;
inline constexpr std::uint32_t kStackSecondFill = 0xFF172332;
inline constexpr std::uint32_t kStackSecondBorder = 0xFF31414F;
inline constexpr std::uint32_t kWaveBar = 0xFFB7D4F0;
inline constexpr std::uint32_t kWaveCenter = 0xFF59718A;
inline constexpr std::uint32_t kNameText = 0xFFE2EDF8;
inline constexpr std::uint32_t kCountText = 0xFFB7D4F0;

inline std::vector<float> BuildDragCardEnvelope(const std::vector<float>& peaks, int channels, int bars) {
    if (peaks.empty() || bars <= 0) return {};
    const int safeChannels = (std::max)(1, channels);
    const int frames = (int)(peaks.size() / (size_t)safeChannels);
    if (frames <= 0) return {};

    std::vector<float> envelope((size_t)bars, 0.0f);
    for (int frame = 0; frame < frames; ++frame) {
        float framePeak = 0.0f;
        for (int ch = 0; ch < safeChannels; ++ch) {
            const size_t index = (size_t)(frame * safeChannels + ch);
            if (index < peaks.size()) framePeak = (std::max)(framePeak, std::fabs(peaks[index]));
        }
        const int bar = (int)(((int64_t)frame * bars) / frames);
        if (bar >= 0 && bar < bars) {
            envelope[(size_t)bar] = (std::max)(envelope[(size_t)bar], framePeak);
        }
    }
    for (float& value : envelope) value = std::clamp(value, 0.0f, 1.0f);
    return envelope;
}

struct CardSpec {
    std::wstring fileName;              // 显示在主卡上的文件名
    int itemCount = 1;                  // 同一次拖出的文件数（>1 显示薄叠层与 ×N）
    std::vector<float> envelope;        // 每根波形柱的幅度（0..1，从左到右）
    bool hasSourceRect = false;         // 从主波形起拖时，卡片由波形区域缩成小卡
    int sourceLeft = 0;                 // 源波形区域（屏幕像素）
    int sourceTop = 0;
    int sourceWidth = 0;
    int sourceHeight = 0;
    bool dropIndicator = false;
    bool animationsEnabled = true;      // 系统关闭动画时保留卡片信息，不播缩放与落地
    unsigned int hideMainDelayMs = 0;   // >0 时在起拖后按原设置延时收起主窗口
    std::function<void()> onHideMainDelayElapsed;
};

#ifdef _WIN32
// 把卡片按给定缩放渲染成 BGRA 预乘像素（自上而下），供测试与离屏预览核对。
bool RenderToPixels(const CardSpec& spec, float scaleX, float scaleY,
                    unsigned char captionOpacity, unsigned char stackOpacity,
                    std::vector<unsigned char>& outPixels, int& outWidth, int& outHeight);

// 起拖时调用：创建并显示小卡，开始跟手。
void BeginDrag(const CardSpec& spec);

void UpdateDragPosition();
void SetDropIndicator(bool active);

// OLE 拖放结束：dropped=true 播放轻放动效后收起，false 立即收起。
void EndDrag(bool dropped);

// 安全清理：立即销毁窗口与位图，不播放动效。
void CancelNow();

bool IsActive();

#endif  // _WIN32

}  // namespace HarkenSearch::AudioDragCard
