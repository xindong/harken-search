#pragma once

#include "clippackage/ClipPackageFormat.h"
#include "wavpack_decoding_backend.h"

namespace harken::clippackage {
extern const ma_decoding_backend_vtable PreviewBackend;
}

namespace Platform::Audio {
inline void ApplyDecodingBackends(ma_decoder_config& config) {
    // WavPack installs its own table; append the clip package mix preview
    // backend after it so both custom decoders stay available.
    WavPack::ApplyDecodingBackend(config);
    static const ma_decoding_backend_vtable* backends[2] = {nullptr, nullptr};
    if (config.customBackendCount > 0 && config.ppCustomBackendVTables != nullptr)
        backends[0] = config.ppCustomBackendVTables[0];
    backends[1] = &harken::clippackage::PreviewBackend;
    config.ppCustomBackendVTables = const_cast<ma_decoding_backend_vtable**>(backends);
    config.customBackendCount = 2;
}

inline void ApplyApplicationDecodingBackends(ma_decoder_config& config) {
    if constexpr (harken::clippackage::AppEnabled)
        ApplyDecodingBackends(config);
    else
        WavPack::ApplyDecodingBackend(config);
}
}  // namespace Platform::Audio
