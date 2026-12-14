#include "named_pipe_exchange.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <cstdio>

namespace Platform {

bool ExchangeNamedPipeLine(const std::string& pipeName, const std::string& request,
                           std::string& response, unsigned waitMilliseconds) {
    const std::wstring name(pipeName.begin(), pipeName.end());
    if (!WaitNamedPipeW(name.c_str(), waitMilliseconds)) return false;
    HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    std::string payload = request;
    payload.push_back('\n');
');
    DWORD written = 0;
    std::string incoming(8192, '\0');
    DWORD read = 0;
    const bool sent = WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()),
                                &written, nullptr) != FALSE;
    const bool received = sent && ReadFile(pipe, &incoming[0],
                                           static_cast<DWORD>(incoming.size()), &read, nullptr) != FALSE
                         && read > 0;
    if (received) {
        incoming.resize(read);
        const auto newline = incoming.find('\n');
');
        if (newline != std::string::npos) incoming.resize(newline);
        response = incoming;
    }
    CloseHandle(pipe);
    return received;
}

bool SetStandardStreamsBinary() {
    return _setmode(_fileno(stdin), _O_BINARY) != -1 && _setmode(_fileno(stdout), _O_BINARY) != -1;
}

}
#else
namespace Platform {
bool ExchangeNamedPipeLine(const std::string&, const std::string&, std::string&, unsigned) { return false; }
bool SetStandardStreamsBinary() { return true; }
}
#endif
