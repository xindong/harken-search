#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace HarkenSearch {

struct AcousticAnalysis;

bool IsCompressedAcoustic(const void* bytes, size_t size);
std::vector<uint8_t> CompressAcoustic(const void* bytes, size_t size);
bool DecodeStoredAcoustic(const void* bytes, size_t size, AcousticAnalysis& out);

} // namespace HarkenSearch
