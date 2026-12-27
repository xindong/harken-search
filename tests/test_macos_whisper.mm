#include "platform/whisper_macos.h"
#include <cstdio>

int main() {
    if (Platform::SimplifyWhisperTranscript("語音識別 123") != "语音识别 123") return 1;
    if (Platform::SimplifyWhisperTranscript("English") != "English") return 2;
    std::atomic<bool> stop{false};
    if (Platform::DownloadWhisperModel("../tiny", "unused", stop, {})) return 3;
    if (Platform::DownloadWhisperModel("tiny", "", stop, {})) return 4;
    stop = true;
    if (Platform::DownloadWhisperModel("tiny", "unused", stop, {})) return 5;
    std::puts("PASS: Chinese conversion, English preservation, invalid name/path, shutdown");
}
