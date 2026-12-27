#pragma once

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

namespace aura::waveform {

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
