#include "AcousticStorageCodec.h"
#include "AcousticSimilarity.h"
#include "DiagnosticBundleMinizDecls.h"
#include <cstring>

namespace HarkenSearch {
namespace {

constexpr uint8_t kMagic[] = {'H', 'K', 'C', '1'};
constexpr size_t kHeaderBytes = 8;
constexpr size_t kMinCompressionBytes = 1024;

void ReorderAcousticBytes(const uint8_t* input, uint8_t* output, size_t size, bool restoring) {
    const size_t words = size / 4;
    for (size_t lane = 0; lane < 4; ++lane) {
        for (size_t word = 0; word < words; ++word) {
            if (restoring) output[word * 4 + lane] = input[lane * words + word];
            else output[lane * words + word] = input[word * 4 + lane];
        }
    }
}

} // namespace

bool IsCompressedAcoustic(const void* bytes, size_t size) {
    return bytes && size >= sizeof(kMagic) && std::memcmp(bytes, kMagic, sizeof(kMagic)) == 0;
}

std::vector<uint8_t> CompressAcoustic(const void* bytes, size_t size) {
    if (!bytes || size < kMinCompressionBytes || size > AcousticAnalysis::SerializedSizeLimit() ||
        size % 4 != 0 || IsCompressedAcoustic(bytes, size)) return {};

    std::vector<uint8_t> reordered(size);
    ReorderAcousticBytes(static_cast<const uint8_t*>(bytes), reordered.data(), size, false);
    std::vector<uint8_t> packed(size);
    auto packedSize = static_cast<mz_ulong>(packed.size() - kHeaderBytes);
    if (mz_compress2(packed.data() + kHeaderBytes, &packedSize, reordered.data(),
                     static_cast<mz_ulong>(size), MZ_BEST_SPEED) != MZ_OK ||
        packedSize + kHeaderBytes >= size) return {};

    std::memcpy(packed.data(), kMagic, sizeof(kMagic));
    for (size_t index = 0; index < 4; ++index) {
        packed[4 + index] = static_cast<uint8_t>(size >> (index * 8));
    }
    packed.resize(kHeaderBytes + packedSize);
    return packed;
}

bool DecodeStoredAcoustic(const void* bytes, size_t size, AcousticAnalysis& out) {
    if (!bytes || size > AcousticAnalysis::SerializedSizeLimit()) return false;
    if (!IsCompressedAcoustic(bytes, size)) return AcousticAnalysis::Deserialize(bytes, size, out);
    if (size <= kHeaderBytes) return false;

    const auto* packed = static_cast<const uint8_t*>(bytes);
    size_t rawSize = 0;
    for (size_t index = 0; index < 4; ++index) {
        rawSize |= static_cast<size_t>(packed[4 + index]) << (index * 8);
    }
    if (rawSize <= size || rawSize > AcousticAnalysis::SerializedSizeLimit() || rawSize % 4 != 0)
        return false;

    std::vector<uint8_t> reordered(rawSize);
    auto written = static_cast<mz_ulong>(rawSize);
    auto consumed = static_cast<mz_ulong>(size - kHeaderBytes);
    if (mz_uncompress2(reordered.data(), &written, packed + kHeaderBytes, &consumed) != MZ_OK ||
        written != rawSize || consumed != size - kHeaderBytes) return false;

    std::vector<uint8_t> raw(rawSize);
    ReorderAcousticBytes(reordered.data(), raw.data(), rawSize, true);
    return AcousticAnalysis::Deserialize(raw.data(), raw.size(), out);
}

} // namespace HarkenSearch
