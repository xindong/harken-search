#pragma once

#include "clippackage/ClipPackageFormat.h"
#include "clippackage/ReaperProject.h"
#include "wavpack_decoding_backend.h"

namespace Platform::Audio {

// Appends the clip-package mix preview backend after WavPack. The decoder
// types stay in the platform source.
void ApplyDecodingBackends(void* config, bool includeClipPackage = true);

inline void ApplyApplicationDecodingBackends(void* config) {
    if constexpr (harken::clippackage::AppEnabled || harken::reaper_project::AppEnabled)
        ApplyDecodingBackends(config, harken::clippackage::AppEnabled);
    else
        WavPack::ApplyDecodingBackend(config);
}

}  // namespace Platform::Audio
