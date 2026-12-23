#include "platform/audio_decoding_backends.h"

#include "../../thirdparty/miniaudio.h"

namespace harken::clippackage {
extern const ma_decoding_backend_vtable PreviewBackend;
extern const ma_decoding_backend_vtable ReaperPreviewBackend;
}

namespace Platform::Audio {

void ApplyDecodingBackends(void* configPointer, bool includeClipPackage) {
    auto& config = *static_cast<ma_decoder_config*>(configPointer);
    // WavPack installs its own table; append the clip package mix preview
    // backend after it so both custom decoders stay available.
    WavPack::ApplyDecodingBackend(&config);
    const auto* wavpack = config.customBackendCount > 0 && config.ppCustomBackendVTables
        ? config.ppCustomBackendVTables[0] : nullptr;
    static const ma_decoding_backend_vtable* const all[] = {wavpack, &harken::clippackage::PreviewBackend};
    static const ma_decoding_backend_vtable* const projects[] = {wavpack, &harken::clippackage::ReaperPreviewBackend};
    config.ppCustomBackendVTables = const_cast<ma_decoding_backend_vtable**>(includeClipPackage ? all : projects);
    config.customBackendCount = 2;
}

}  // namespace Platform::Audio
