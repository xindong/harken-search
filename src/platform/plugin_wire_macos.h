#pragma once

// Private, same-build protocol. A worker owns one library and never sends pointers.
// A call can issue synchronous requests back to the UI until it returns "done".
#include "../../sdk/include/harken_plugin.h"
#include "../../thirdparty/nlohmann_json.hpp"
#include <cerrno>
#include <stdexcept>
#include <system_error>
#include <sys/socket.h>
#include <unistd.h>

inline void to_json(nlohmann::json& j, const HkRect& r) { j = {r.x,r.y,r.w,r.h}; }
inline void from_json(const nlohmann::json& j, HkRect& r) {
    r = {j.at(0),j.at(1),j.at(2),j.at(3)};
}

namespace harken::plugins::wire {
using Json = nlohmann::json;
constexpr int socketFd = 3, libraryFd = 4;
constexpr size_t maxBytes = 64 * 1024 * 1024;

inline void Transfer(int fd, void* data, size_t left, bool writing) {
    auto* p = static_cast<unsigned char*>(data);
    while (left) {
        const auto n = writing ? send(fd, p, left, 0) : recv(fd, p, left, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::system_error(n == 0 ? EPIPE : errno, std::generic_category(), "plugin channel");
        left -= n;
        p += n;
    }
}
inline void Send(int fd, const Json& message) {
    auto bytes = Json::to_msgpack(message);
    if (bytes.size() > maxBytes) throw std::length_error("plugin packet");
    uint32_t size = static_cast<uint32_t>(bytes.size());
    Transfer(fd, &size, sizeof(size), true);
    Transfer(fd, bytes.data(), size, true);
}
inline Json Receive(int fd) {
    uint32_t size = 0;
    Transfer(fd, &size, sizeof(size), false);
    if (!size || size > maxBytes) throw std::length_error("plugin packet");
    std::vector<uint8_t> bytes(size);
    Transfer(fd, bytes.data(), size, false);
    return Json::from_msgpack(bytes);
}
inline const char* Str(const Json& j) { return j.get_ref<const std::string&>().c_str(); }
inline void Copy(const Json& j, char* out, uint32_t cap) {
    if (!out || !cap) return;
    const auto& text = j.get_ref<const std::string&>();
    auto n = std::min<size_t>(text.size(), cap-1);
    while (n && n < text.size() && (text[n] & 0xc0) == 0x80) --n;
    std::memcpy(out, text.data(), n);
    out[n] = 0;
}
}
