// AppState::performGlobalMemoryGC 的实现：按预算淘汰波形缓存、清封面纹理、卸载很久没看的标签页。
// 函数体从 main.cpp 原样搬来；声明在 AppState.h。

#include "AppState.h"

#include "BuildConfig.h"
#include "CoverModule.h"
#include "DiagnosticsLogger.h"
#include "MemoryBudget.h"
#include "MiniWaveformPresentation.h"
#include "ModuleUI.h"

#include "imgui.h"

#include <chrono>
#include <cstddef>
#include <cstdint>

// Memory usage tracking and explicit cache compaction.
void AppState::performGlobalMemoryGC() {
    double startTime = ImGui::GetTime();
    const double kInactiveTabUnloadSec = 600.0;  // 10 分钟未激活则卸载该标签页数据

#if AURA_BUILD_DIAGNOSTICS
    auto gcStageStart = std::chrono::steady_clock::now();
    const auto logGcStage = [&](const char* stage) {
        const auto stageEnd = std::chrono::steady_clock::now();
        DiagnosticsLogger::instance().logPerformance(
            "TabSwitch", stage,
            std::chrono::duration<double, std::milli>(stageEnd - gcStageStart).count());
        gcStageStart = stageEnd;
    };
#endif
    // 1. 清理过期的波形缓存
    // 波形缓存按 filePath 索引，跨 Tab 共用；切换 Tab 时不应无脑清空。
    // 有 memoryBudget 时按预算 LRU 驱逐；无 memoryBudget 时才退化为核清。
    if (memoryBudget) {
        uint64_t wUsage = memoryBudget->getCurrentUsage(MemoryBudget::CacheType::Waveform);
        uint64_t wBudget = memoryBudget->getBudgetConfig().waveformBudget;
        if (wUsage > wBudget) {
            uint64_t over = wUsage - wBudget;
            auto evicted = memoryBudget->evictLRU(MemoryBudget::CacheType::Waveform, over);
            for (const auto& e : evicted)
                ReleaseWaveformEvictedEntry(*this, e.key,
                    MiniWaveformPresentation::Removal::BudgetEviction);
        }
    } else {
        waveformCache.clear();
    }
    // 待处理队列始终清空：旧 Tab 的 pending 请求对新 Tab 无意义
    waveformUrgentPending.clear();
    waveformNormalPending.clear();
    waveformPendingSet.clear();

#if AURA_BUILD_DIAGNOSTICS
    logGcStage("GcWaveform");
#endif
    // 2. 清理封面纹理缓存（非可见部分的 GPU 资源）
    CoverModule::ClearAllCoverCaches();
#if AURA_BUILD_DIAGNOSTICS
    logGcStage("GcCoverCache");
#endif

    // 3. 非活动标签页数据卸载：只保留筛选条件，清空 searchResults，切回时自动重跑查询
    for (size_t i = 0; i < listTabs.size(); i++) {
        ListTab& tab = listTabs[i];
        if (tab.isLocked) continue;
        if ((int)i == activeTabIndex) continue;
        double elapsed = startTime - tab.lastActivatedAt;
        if (tab.lastActivatedAt > 0.0 && elapsed >= kInactiveTabUnloadSec) {
            tab.searchResults.clear();
            tab.searchResults.shrink_to_fit();
            tab.coverFacets.clear();
            tab.pathFacets.clear();
            tab.loadedCount = 0;
            tab.dataUnloaded = true;
            tab.searchResultsSyncGen = 0;
            tab.facetsSyncGen = 0;
        }
    }

#if AURA_BUILD_DIAGNOSTICS
    logGcStage("GcTabUnload");
#endif
    // 4. 释放当前活动容器预留空间 (关键：shrink_to_fit 才会把内存还给系统)
    searchResults.shrink_to_fit();
    waveformUrgentPending.shrink_to_fit();
    waveformNormalPending.shrink_to_fit();
#if AURA_BUILD_DIAGNOSTICS
    logGcStage("GcShrink");
#endif

    lastGCPerformanceTime = ImGui::GetTime() - startTime;
    DIAG_SYSTEM_FMT("Memory", "Global GC completed in %.3fs", lastGCPerformanceTime);
}
