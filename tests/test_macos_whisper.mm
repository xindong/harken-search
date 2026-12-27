#include "platform/whisper_macos.h"
#include <cstdio>
#include <filesystem>

int main() {
    if (Platform::SimplifyWhisperTranscript("語音識別 123") != "语音识别 123") return 1;
    if (Platform::SimplifyWhisperTranscript("English") != "English") return 2;
    std::atomic<bool> stop{false};
    if (Platform::DownloadWhisperModel("../tiny", "unused", stop, {})) return 3;
    if (Platform::DownloadWhisperModel("tiny", "", stop, {})) return 4;
    stop = true;
    if (Platform::DownloadWhisperModel("tiny", "unused", stop, {})) return 5;
    const auto tmp = std::filesystem::temp_directory_path().string();
    const auto first = Platform::CreateWhisperOutputDirectory(tmp);
    const auto second = Platform::CreateWhisperOutputDirectory(tmp);
    if (first == second || !std::filesystem::is_directory(first) ||
        !std::filesystem::is_directory(second)) return 6;
    std::filesystem::remove(first);
    std::filesystem::remove(second);
    std::puts("PASS: Chinese conversion, English preservation, invalid name/path, shutdown, unique output");
}
