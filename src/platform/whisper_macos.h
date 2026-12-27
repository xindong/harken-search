#pragma once

#include <atomic>
#include <functional>
#include <string>

namespace Platform {
std::string CreateWhisperOutputDirectory(const std::string& root);
std::string SimplifyWhisperTranscript(const std::string& text);

// Blocking. Called only on the model worker, never the UI thread.
bool DownloadWhisperModel(const std::string& name, const std::string& path,
                          const std::atomic<bool>& stopping,
                          const std::function<void(float)>& progress);
}
