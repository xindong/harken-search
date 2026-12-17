#pragma once

#include <cstdint>
#include <string>
#include <type_traits>

namespace Platform::PluginModule {

// @stage7-contract
// API contract: paths are UTF-8 and only borrowed for the call. Module owns the pinned file
// handle; a loaded library stays mapped until the process ends. Everything here belongs to the
// UI thread except NoteCrash, which the crash handler calls on the failing thread.

// Where plugins live on this machine; the same for every user, and only administrators can
// change it once SecureFolder has run elevated.
std::string SharedFolder(const std::string& name);
std::string MusicFolder();

// Whether the pointer is over a window of another program.
bool PointerOverOtherProgram();

// True when the folder can be trusted: it is a real folder and, when Harken runs elevated,
// from now on only administrators can write to it.
bool SecureFolder(const std::string& path);

class Module {
public:
    Module() = default;
    ~Module();
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    // Holds the file so that what gets checked is what gets loaded.
    bool Pin(const std::string& path);
    // Loads the pinned library and returns its exported function, or nullptr.
    void* Load(const char* function);

private:
    std::string path_;
    void* file_ = nullptr;
};

// Runs a call into a plugin. False when it crashed instead of returning.
bool Guarded(void (*call)(void*), void* context, std::uint32_t* code) noexcept;

template <class Call>
bool Guarded(Call&& call, std::uint32_t* code = nullptr) noexcept {
    return Guarded([](void* context) { (*static_cast<std::remove_reference_t<Call>*>(context))(); },
                   const_cast<void*>(static_cast<const void*>(&call)), code);
}

// For a crash Harken cannot survive, such as one on a plugin's own thread: when the address
// lies in a library below `root`, writes that library's path (relative to root) to `note`.
void WatchCrashes(const std::string& root, const std::string& note);
bool NoteCrash(const void* address) noexcept;

}
