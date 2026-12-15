#pragma once

#include "clippackage/ClipPackageFormat.h"
#include "wavpack_decoding_backend.h"

namespace Platform::Audio {

// Appends the clip-package mix preview backend after WavPack. The decoder
// types stay in the platform source.
void ApplyDecodingBackends(void* config);

inline void ApplyApplicationDecodingBackends(void* config) {
    if constexpr (harken::clippackage::AppEnabled)
        ApplyDecodingBackends(config);
    else
        WavPack::ApplyDecodingBackend(config);
}

}  // namespace Platform::Audio
