#pragma once

#include <optional>

namespace Platform::WavPack {

void ApplyDecodingBackend(void* config);
std::optional<bool> IsLossless(const void* decoder);


// @stage7-contract
// Applies the bundled WavPack decoder as a custom decoder backend so .wv
// files decode through the same path as the built-in formats. The backend
// registers after the built-in decoders and rejects anything it cannot open,
// so existing formats keep their current behaviour.

#ifdef HARKEN_TEST_WAVPACK_VERIFICATION_COUNT
unsigned int CorrectionVerificationCountForTest();
#endif

#ifdef HARKEN_TEST_WAVPACK_OPEN_COUNT
// How many times the WavPack library was asked to open a file.
unsigned int OpenAttemptCountForTest();
#endif

}  // namespace Platform::WavPack
