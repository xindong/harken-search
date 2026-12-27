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
#elif defined(__APPLE__)
#include "external_ai_socket_macos.h"

namespace Platform {

bool ExchangeNamedPipeLine(const std::string& pipeName, const std::string& request,
                           std::string& response, unsigned waitMilliseconds)
{
    using namespace ExternalAiSocket;
    sockaddr_un address{};
    if (!Address(pipeName, address)) return false;
    Descriptor peer(socket(AF_UNIX, SOCK_STREAM, 0));
    if (!peer || !Configure(peer.get())) return false;

    const auto deadline = Clock::now() + std::chrono::milliseconds(waitMilliseconds);
    const auto neverStop = [] { return false; };
    if (connect(peer.get(), reinterpret_cast<const sockaddr*>(&address), address.sun_len) != 0) {
        if (errno != EINPROGRESS || !Wait(peer.get(), POLLOUT, deadline, neverStop)) return false;
        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(peer.get(), SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0) return false;
    }
    return SameUser(peer.get()) &&
           WriteLine(peer.get(), request, Clock::now() + std::chrono::seconds(5), neverStop) &&
           ReadLine(peer.get(), response, Clock::now() + std::chrono::seconds(20), neverStop);
}

bool SetStandardStreamsBinary() { return true; }

}

#else
namespace Platform {
bool ExchangeNamedPipeLine(const std::string&, const std::string&, std::string&, unsigned) { return false; }
bool SetStandardStreamsBinary() { return true; }
}
#endif
