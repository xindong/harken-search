#include "Capture.h"

#include <miniaudio.h>

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace harken::loopback {
namespace {
using Microsoft::WRL::ComPtr;
constexpr std::uint64_t kTicksPerSecond = 10000000;
constexpr std::uint64_t kPacketGrace = kTicksPerSecond * 15 / 100;
constexpr PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

struct ComScope {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() { if (SUCCEEDED(status)) CoUninitialize(); }
    bool Ready() const { return SUCCEEDED(status) || status == RPC_E_CHANGED_MODE; }
};

struct FreeComMemory {
    void operator()(void* pointer) const { CoTaskMemFree(pointer); }
};

struct CloseEvent {
    void operator()(void* event) const { if (event) CloseHandle(event); }
};

std::string Utf8(const wchar_t* text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string result(size > 0 ? size - 1 : 0, '\0');
    if (!result.empty()) WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring Wide(const std::string& text) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring result(size > 0 ? size - 1 : 0, L'\0');
    if (!result.empty()) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, result.data(), size);
    return result;
}

ComPtr<IMMDeviceEnumerator> Enumerator() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(enumerator.GetAddressOf()));
    return enumerator;
}

std::uint64_t ClockNow() {
    static const auto frequency = [] {
        LARGE_INTEGER count{};
        QueryPerformanceFrequency(&count);
        return static_cast<std::uint64_t>(count.QuadPart);
    }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    const auto ticks = static_cast<std::uint64_t>(counter.QuadPart);
    return (ticks / frequency) * kTicksPerSecond + (ticks % frequency) * kTicksPerSecond / frequency;
}

Frame TimeToFrames(std::uint64_t ticks, unsigned rate) {
    return (ticks / kTicksPerSecond) * rate + ((ticks % kTicksPerSecond) * rate + kTicksPerSecond / 2) /
        kTicksPerSecond;
}

ma_format SampleFormat(const WAVEFORMATEX& format) {
    auto tag = format.wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && format.cbSize >= 22) {
        const auto& subtype = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).SubFormat;
        constexpr GUID pcm = {1, 0, 0x0010, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
        constexpr GUID ieee = {3, 0, 0x0010, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
        if (IsEqualGUID(subtype, pcm)) tag = WAVE_FORMAT_PCM;
        else if (IsEqualGUID(subtype, ieee)) tag = WAVE_FORMAT_IEEE_FLOAT;
    }
    if (tag == WAVE_FORMAT_IEEE_FLOAT && format.wBitsPerSample == 32) return ma_format_f32;
    if (tag != WAVE_FORMAT_PCM) return ma_format_unknown;
    switch (format.wBitsPerSample) {
    case 8: return ma_format_u8;
    case 16: return ma_format_s16;
    case 24: return ma_format_s24;
    case 32: return ma_format_s32;
    default: return ma_format_unknown;
    }
}

bool NearlyFull(const std::filesystem::path& path) {
    std::error_code error;
    const auto space = std::filesystem::space(path.parent_path(), error);
    return !error && space.available < 8 * 1024 * 1024;
}
}

std::vector<Endpoint> Capture::Endpoints() {
    ComScope com;
    if (!com.Ready()) return {};
    auto enumerator = Enumerator();
    if (!enumerator) return {};
    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.GetAddressOf())))
        return {};
    UINT count = 0;
    collection->GetCount(&count);
    std::vector<Endpoint> result;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(index, device.GetAddressOf()))) continue;
        LPWSTR id = nullptr;
        if (FAILED(device->GetId(&id))) continue;
        std::unique_ptr<wchar_t, FreeComMemory> ownedId(id);
        Endpoint entry{Utf8(id), {}};
        ComPtr<IPropertyStore> properties;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, properties.GetAddressOf()))) {
            PROPVARIANT name{};
            if (SUCCEEDED(properties->GetValue(kFriendlyName, &name)) &&
                name.vt == VT_LPWSTR && name.pwszVal)
                entry.name = Utf8(name.pwszVal);
            PropVariantClear(&name);
        }
        if (entry.name.empty()) entry.name = entry.id;
        result.push_back(std::move(entry));
    }
    return result;
}

Capture::~Capture() {
    Stop();
    if (thread_.joinable()) thread_.join();
}

bool Capture::Start(CaptureSettings settings) {
    if (busy_) return false;
    if (thread_.joinable()) thread_.join();
    stop_ = false;
    error_ = CaptureError::None;
    statusCode_ = 0;
    busy_ = true;
    try {
        thread_ = std::thread([this, settings = std::move(settings)] {
            try {
                Run(settings);
            } catch (const std::bad_alloc&) {
                error_ = CaptureError::Memory;
            } catch (...) {
                error_ = CaptureError::Write;
            }
            try {
                history_.Stop();
            } catch (...) {
                error_ = CaptureError::Memory;
            }
            busy_ = false;
        });
    } catch (...) {
        error_ = CaptureError::Start;
        busy_ = false;
        return false;
    }
    return true;
}

void Capture::Stop() { stop_ = true; }

void Capture::Run(const CaptureSettings& settings) {
    const auto fail = [this](CaptureError error, HRESULT status = S_OK) {
        statusCode_ = status;
        error_ = error;
    };
    ComScope com;
    if (!com.Ready()) return fail(CaptureError::Start, com.status);
    auto enumerator = Enumerator();
    if (!enumerator) return fail(CaptureError::Endpoint);
    ComPtr<IMMDevice> endpoint;
    HRESULT status = settings.endpointId.empty()
        ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, endpoint.GetAddressOf())
        : enumerator->GetDevice(Wide(settings.endpointId).c_str(), endpoint.GetAddressOf());
    if (FAILED(status)) return fail(CaptureError::Endpoint, status);
    ComPtr<IMMEndpoint> direction;
    EDataFlow flow = eAll;
    if (FAILED(endpoint.As(&direction)) || FAILED(direction->GetDataFlow(&flow)) || flow != eRender)
        return fail(CaptureError::Endpoint);
    DWORD state = 0;
    if (FAILED(status = endpoint->GetState(&state)) || state != DEVICE_STATE_ACTIVE)
        return fail(CaptureError::Endpoint, status);
    ComPtr<IAudioClient> client;
    if (FAILED(status = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                          reinterpret_cast<void**>(client.GetAddressOf()))))
        return fail(CaptureError::Start, status);
    WAVEFORMATEX* format = nullptr;
    if (FAILED(status = client->GetMixFormat(&format))) return fail(CaptureError::Format, status);
    std::unique_ptr<WAVEFORMATEX, FreeComMemory> ownedFormat(format);
    const auto sampleFormat = SampleFormat(*format);
    const unsigned channels = format->nChannels;
    const unsigned rate = format->nSamplesPerSec;
    if ((channels != 1 && channels != 2) || !rate || rate > 384000 || sampleFormat == ma_format_unknown ||
        ma_get_bytes_per_frame(sampleFormat, channels) != format->nBlockAlign)
        return fail(CaptureError::Format);

    std::unique_ptr<void, CloseEvent> ready(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!ready) return fail(CaptureError::Start, HRESULT_FROM_WIN32(GetLastError()));
    if (FAILED(status = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                          AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                          0, 0, format, nullptr)) ||
        FAILED(status = client->SetEventHandle(ready.get())))
        return fail(CaptureError::Start, status);
    ComPtr<IAudioCaptureClient> capture;
    if (FAILED(status = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()))))
        return fail(CaptureError::Start, status);
    if (stop_) return;
    const auto origin = ClockNow();
    if (FAILED(status = client->Start())) return fail(CaptureError::Start, status);
    if ((!settings.rollingSeconds && NearlyFull(settings.scratch)) ||
        !history_.Begin(rate, settings.rollingSeconds, settings.scratch))
        return fail(CaptureError::Write);

    Frame written = 0;
    Frame lastAudioEnd = 0;
    std::uint64_t lastCheck = origin;
    std::vector<float> samples;
    const auto addSilence = [&](Frame end) {
        if (end <= written) return true;
        if (!history_.Append(nullptr, end - written, channels)) return false;
        written = end;
        return true;
    };
    while (true) {
        const bool stopping = stop_;
        UINT32 packet = 0;
        while (SUCCEEDED(status = capture->GetNextPacketSize(&packet)) && packet) {
            BYTE* bytes = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 timestamp = 0;
            status = capture->GetBuffer(&bytes, &frames, &flags, nullptr, &timestamp);
            if (status == AUDCLNT_S_BUFFER_EMPTY) break;
            if (FAILED(status)) return fail(CaptureError::Disconnected, status);
            Frame start = written;
            const auto now = ClockNow();
            if (!(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) && timestamp <= now + kPacketGrace) {
                start = timestamp >= origin ? TimeToFrames(timestamp - origin, rate) : 0;
                const auto difference = start > written ? start - written : written - start;
                if (lastAudioEnd && lastAudioEnd == written && difference < rate / 25 &&
                    !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) start = written;
            }
            const auto skip = written > start ? std::min<Frame>(written - start, frames) : 0;
            const auto usable = frames - skip;
            bool ok = addSilence(start);
            if (ok && usable) {
                const float* source = nullptr;
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && bytes) {
                    samples.resize(usable * channels);
                    ma_pcm_convert(samples.data(), ma_format_f32, bytes + skip * format->nBlockAlign,
                                   sampleFormat, usable * channels, ma_dither_mode_none);
                    source = samples.data();
                }
                ok = history_.Append(source, usable, channels);
                if (ok) {
                    written += usable;
                    lastAudioEnd = written;
                }
            }
            status = capture->ReleaseBuffer(frames);
            if (!ok) return fail(CaptureError::Write);
            if (FAILED(status)) return fail(CaptureError::Disconnected, status);
        }
        if (FAILED(status)) return fail(CaptureError::Disconnected, status);
        const auto now = ClockNow();
        if (now - lastCheck >= kTicksPerSecond / 2) {
            lastCheck = now;
            if (FAILED(status = endpoint->GetState(&state)) || state != DEVICE_STATE_ACTIVE)
                return fail(CaptureError::Disconnected, status);
            if (!settings.rollingSeconds && NearlyFull(settings.scratch)) return fail(CaptureError::Write);
        }
        const auto elapsed = now - origin;
        if (stopping || elapsed > kPacketGrace) {
            if (!addSilence(TimeToFrames(stopping ? elapsed : elapsed - kPacketGrace, rate)))
                return fail(CaptureError::Write);
        }
        if (stopping) break;
        if (WaitForSingleObject(ready.get(), 20) == WAIT_FAILED)
            return fail(CaptureError::Disconnected, HRESULT_FROM_WIN32(GetLastError()));
    }
    client->Stop();
}

}
