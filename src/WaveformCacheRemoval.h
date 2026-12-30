#pragma once

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

namespace aura::waveform {

// Keep the count limit while preferring entries not drawn by the last UI pass.
// If every cached entry is visible, still make room rather than growing the cache.
template <typename State>
void EvictFallbackMiniWaveform(State& state) {
    auto& cache = state.waveformCache;
    if (cache.empty()) return;
    const auto victim = std::find_if(cache.begin(), cache.end(), [&](const auto& entry) {
        return state.visibleFilePaths.count(entry.first) == 0 &&
               state.previousVisibleFilePaths.count(entry.first) == 0;
    });
    cache.erase(victim == cache.end() ? cache.begin() : victim);
}

// Sweep each cache once when a folder removal completes.
template <typename State, typename Textures, typename MatchesPath, typename ReleaseTexture>
void ClearWaveformUiCachesMatching(State& state, Textures& textures,
                                   MatchesPath matchesPath, ReleaseTexture releaseTexture) {
    for (auto it = state.waveformCache.begin(); it != state.waveformCache.end();) {
        it = matchesPath(it->first) ? state.waveformCache.erase(it) : std::next(it);
    }
    for (auto it = state.waveformFailed.begin(); it != state.waveformFailed.end();) {
        it = matchesPath(*it) ? state.waveformFailed.erase(it) : std::next(it);
    }
    for (auto it = state.waveformMiniCacheMiss.begin(); it != state.waveformMiniCacheMiss.end();) {
        it = matchesPath(*it) ? state.waveformMiniCacheMiss.erase(it) : std::next(it);
    }
    for (auto it = textures.begin(); it != textures.end();) {
        if (!matchesPath(it->first)) {
            ++it;
            continue;
        }
        if (it->second.textureId != 0) {
            releaseTexture(it->second.textureId);
        }
        it = textures.erase(it);
    }
}

template <typename State, typename Textures, typename ReleaseTexture>
void ClearRemovedWaveformUiCaches(State& state, Textures& textures,
                                  const std::vector<std::string>& sortedRemovedPaths,
                                  ReleaseTexture releaseTexture) {
    ClearWaveformUiCachesMatching(state, textures, [&](const std::string& path) {
        return std::binary_search(sortedRemovedPaths.begin(), sortedRemovedPaths.end(), path);
    }, releaseTexture);
}

} // namespace aura::waveform
