#pragma once

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace Platform::ExternalAiSocket {

using Clock = std::chrono::steady_clock;
inline constexpr std::size_t MaxMessageBytes = 64 * 1024;

class Descriptor {
public:
    explicit Descriptor(int fd) : fd_(fd) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    ~Descriptor() { if (fd_ >= 0) close(fd_); }
    int get() const { return fd_; }
    explicit operator bool() const { return fd_ >= 0; }

private:
    int fd_;
};

inline bool Configure(int fd)
{
    const int enabled = 1;
    return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 && fcntl(fd, F_SETFL, O_NONBLOCK) == 0 &&
           setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) == 0;
}

inline bool SameUser(int fd)
{
    uid_t uid{};
    gid_t gid{};
    return getpeereid(fd, &uid, &gid) == 0 && uid == geteuid();
}

inline bool Address(const std::string& path, sockaddr_un& address)
{
    if (path.empty() || path.size() >= sizeof(address.sun_path)) return false;
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    address.sun_len = SUN_LEN(&address);
    return true;
}

template<typename Stop>
bool Wait(int fd, short events, Clock::time_point deadline, const Stop& stop)
{
    while (!stop()) {
        const auto remaining = deadline - Clock::now();
        if (remaining <= Clock::duration::zero()) return false;
        const auto timeout = std::min(std::chrono::ceil<std::chrono::milliseconds>(remaining), std::chrono::milliseconds(25));
        pollfd interest{fd, events, 0};
        const int status = poll(&interest, 1, static_cast<int>(timeout.count()));
        if (status > 0) return (interest.revents & (events | POLLHUP)) != 0;
        if (status < 0 && errno != EINTR) return false;
    }
    return false;
}

template<typename Stop>
bool ReadLine(int fd, std::string& line, Clock::time_point deadline, const Stop& stop)
{
    char buffer[4096];
    line.clear();
    while (line.size() < MaxMessageBytes && Wait(fd, POLLIN, deadline, stop)) {
        const auto count = read(fd, buffer, std::min(sizeof(buffer), MaxMessageBytes - line.size()));
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (count <= 0) return false;
        const std::string_view chunk(buffer, static_cast<std::size_t>(count));
        const auto newline = chunk.find('\n');
        line.append(chunk.substr(0, newline));
        if (newline != std::string_view::npos) return !line.empty();
    }
    return false;
}

template<typename Stop>
bool WriteLine(int fd, std::string line, Clock::time_point deadline, const Stop& stop)
{
    if (line.size() >= MaxMessageBytes) return false;
    line.push_back('\n');
    std::string_view pending(line);
    while (!pending.empty() && Wait(fd, POLLOUT, deadline, stop)) {
        const auto written = write(fd, pending.data(), pending.size());
        if (written < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (written <= 0) return false;
        pending.remove_prefix(static_cast<std::size_t>(written));
    }
    return pending.empty();
}

}  // namespace Platform::ExternalAiSocket
