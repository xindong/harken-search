#pragma once

#include "wavpack_decoding_backend.h"

namespace harken::clippackage {
extern const ma_decoding_backend_vtable PreviewBackend;
}

namespace Platform::Audio {
inline void ApplyDecodingBackends(ma_decoder_config& config) {
    static const ma_decoding_backend_vtable* const backends[] = {
        &WavPack::Backend(), &harken::clippackage::PreviewBackend
    };
    config.ppCustomBackendVTables = const_cast<ma_decoding_backend_vtable**>(backends);
    config.customBackendCount = sizeof(backends) / sizeof(backends[0]);
}
}
