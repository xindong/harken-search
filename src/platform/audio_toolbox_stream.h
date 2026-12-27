#pragma once

#include <string>

namespace HarkenSearch::MediaFoundationAudio {

// Supplies a path-based streaming decoder for Mac MPEG-4 and ADTS input.
bool ConfigureAudioToolboxStream(void* decoderConfig, const std::string& path);

} // namespace HarkenSearch::MediaFoundationAudio
