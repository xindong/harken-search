#ifdef __APPLE__

#include "named_pipe.h"
#include "../ReaperBridgeProtocol.h"
#include <CoreFoundation/CoreFoundation.h>

namespace Platform::NamedPipe {

MessageExchangeResult ExchangeMessage(std::wstring_view name, std::string_view request,
                                      uint32_t timeout) {
    return ExchangeMessageWithOptions(name, request, timeout, {});
}

MessageExchangeResult ExchangeMessageWithOptions(
    std::wstring_view name, std::string_view request, uint32_t timeout,
    const MessageExchangeOptions& options) {
    // Map only the three DAW channels. Other named-pipe clients retain their
    // existing unsupported result on macOS.
    CFStringRef service = nullptr;
    if (name == HarkenSearch::ReaperBridge::kDefaultPipeName)
        service = CFSTR("com.harken.search.reaper.v3");
    else if (name == L"com.harken.search.cubase.v1") service = CFSTR("com.harken.search.cubase.v1");
    else if (name == L"com.harken.search.nuendo.v1") service = CFSTR("com.harken.search.nuendo.v1");
    if (!service) return {MessageExchangeStatus::Unsupported};
    auto port = CFMessagePortCreateRemote(nullptr, service);
    if (!port) return {MessageExchangeStatus::ConnectFailed};
    auto input = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(request.data()), request.size());
    if (!input) { CFRelease(port); return {MessageExchangeStatus::WriteFailed}; }
    CFDataRef output = nullptr;
    const auto status = CFMessagePortSendRequest(port, 1, input, timeout / 1000.0,
                                                 timeout / 1000.0, kCFRunLoopDefaultMode, &output);
    CFRelease(input);
    CFRelease(port);
    MessageExchangeResult result;
    if (status == kCFMessagePortSuccess && output && CFDataGetLength(output) > 0 &&
        CFDataGetLength(output) <= (options.responseCapacity ? options.responseCapacity : 1024 * 1024)) {
        result.response.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(output)), CFDataGetLength(output));
        if (options.trimTrailingCrLf) result.response.erase(result.response.find_last_not_of("\r\n") + 1);
        result.status = MessageExchangeStatus::Ok;
    } else {
        result.status = status == kCFMessagePortSendTimeout || status == kCFMessagePortReceiveTimeout
            ? MessageExchangeStatus::TimedOut : MessageExchangeStatus::ReadFailed;
    }
    if (output) CFRelease(output);
    return result;
}

struct ServerSession::Impl {};

ServerSession::ServerSession() : impl_(std::make_unique<Impl>()) {}
ServerSession::~ServerSession() = default;
ServerSession::ServerSession(ServerSession&&) noexcept = default;
ServerSession& ServerSession::operator=(ServerSession&&) noexcept = default;

ServerOperationResult ServerSession::Open(std::wstring_view,
                                          uint32_t,
                                          uint32_t,
                                          uint32_t) {
    return {ServerSessionStatus::Unsupported};
}

ServerOperationResult ServerSession::Accept() {
    return {ServerSessionStatus::Unsupported};
}

ServerReadResult ServerSession::Read(uint32_t) {
    ServerReadResult result;
    result.status = ServerSessionStatus::Unsupported;
    return result;
}

ServerOperationResult ServerSession::WriteAndFlush(std::string_view) {
    return {ServerSessionStatus::Unsupported};
}

ServerOperationResult ServerSession::DisconnectAndClose() {
    return {ServerSessionStatus::Unsupported};
}

bool ServerSession::IsOpen() const noexcept {
    return false;
}

} // namespace Platform::NamedPipe

#endif // __APPLE__
