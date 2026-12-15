#include "clippackage/ClipPackage.h"
// Declares PreviewBackend, so the definition below is checked against it.
#include "platform/audio_decoding_backends.h"
#include "../../thirdparty/miniaudio.h"

#include <memory>
#include <string_view>

namespace harken::clippackage {
namespace {
// A decoder for the mix preview that owns the encoded bytes it reads from.
struct PreviewDecoder : ma_decoder {
    std::vector<uint8_t> bytes;
};

std::filesystem::path ToPath(const char *utf8) { return std::filesystem::u8path(utf8); }
std::filesystem::path ToPath(const wchar_t *wide) { return wide; }

// Declines paths that are not clip packages so other backends can try them.
template <class Char> ma_result Open(const Char *path, ma_data_source **output) {
    if (!path || !IsPackagePath(std::basic_string_view<Char>(path)))
        return MA_NO_BACKEND;
    try {
        auto reader = std::make_unique<PreviewDecoder>();
        Archive package(ToPath(path));
        if (!package.Read(Preview, MaxResourceBytes, reader->bytes))
            return MA_INVALID_FILE;
        // Nuendo writes the preview as Ogg Vorbis; packages written here hold
        // WAVE audio. No other encoding is tried on the preview bytes.
        ma_result result = MA_INVALID_FILE;
        for (const auto encoding : {ma_encoding_format_vorbis, ma_encoding_format_wav}) {
            auto config = ma_decoder_config_init(ma_format_f32, 0, 0);
            config.encodingFormat = encoding;
            result = ma_decoder_init_memory(reader->bytes.data(), reader->bytes.size(), &config, reader.get());
            if (result == MA_SUCCESS)
                break;
        }
        if (result != MA_SUCCESS)
            return result;
        *output = static_cast<ma_decoder *>(reader.release());
        return MA_SUCCESS;
    } catch (...) {
        return MA_INVALID_FILE;
    }
}
ma_result OpenUtf8(void *, const char *path, const ma_decoding_backend_config *,
                   const ma_allocation_callbacks *, ma_data_source **out) {
    return Open(path, out);
}
ma_result OpenWide(void *, const wchar_t *path, const ma_decoding_backend_config *,
                   const ma_allocation_callbacks *, ma_data_source **out) {
    return Open(path, out);
}
void Close(void *, ma_data_source *source, const ma_allocation_callbacks *) {
    auto *reader = static_cast<PreviewDecoder *>(static_cast<ma_decoder *>(source));
    ma_decoder_uninit(reader);
    delete reader;
}
} // namespace
extern const ma_decoding_backend_vtable PreviewBackend = {nullptr, OpenUtf8, OpenWide, nullptr, Close};
} // namespace harken::clippackage
