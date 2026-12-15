#include "platform/audio_decoding_backends.h"

#include "../../thirdparty/miniaudio.h"

namespace harken::clippackage {
extern const ma_decoding_backend_vtable PreviewBackend;
}

namespace Platform::Audio {

void ApplyDecodingBackends(void* configPointer) {
    auto& config = *static_cast<ma_decoder_config*>(configPointer);
    // WavPack installs its own table; append the clip package mix preview
    // backend after it so both custom decoders stay available.
    WavPack::ApplyDecodingBackend(&config);
    static const ma_decoding_backend_vtable* backends[2] = {nullptr, nullptr};
    if (config.customBackendCount > 0 && config.ppCustomBackendVTables != nullptr)
        backends[0] = config.ppCustomBackendVTables[0];
    backends[1] = &harken::clippackage::PreviewBackend;
    config.ppCustomBackendVTables = const_cast<ma_decoding_backend_vtable**>(backends);
    config.customBackendCount = 2;
}

}  // namespace Platform::Audio
