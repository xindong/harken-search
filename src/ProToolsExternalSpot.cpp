#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "ProToolsExternalSpot.h"

namespace HarkenSearch::AudioDragCard { void HideForDrop(); }

#if defined(HARKEN_HAS_WINRT_OCR)
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#endif
#include <cmath>
#include <thread>

#if defined(HARKEN_HAS_WINRT_OCR)
namespace winrt::impl {
template <typename D, typename T>
auto consume_Windows_Foundation_Collections_IVectorView<D, T>::GetAt(uint32_t index) const {
    T result{ nullptr };
    check_hresult(WINRT_IMPL_SHIM(winrt::Windows::Foundation::Collections::IVectorView<T>)->GetAt(index, put_abi(result)));
    return result;
}
template <typename D, typename T>
auto consume_Windows_Foundation_Collections_IVectorView<D, T>::Size() const {
    uint32_t size{};
    check_hresult(WINRT_IMPL_SHIM(winrt::Windows::Foundation::Collections::IVectorView<T>)->get_Size(&size));
    return size;
}
}
#endif



#include "Utils.h"
#include <sddl.h>
#include <cstdio>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

extern void AppendDiagLogF(const wchar_t* fmt, ...);

namespace HarkenSearch::ProToolsExternalSpot {
namespace {

constexpr DWORD kXmlrData = 0x584D4C52; // multi-char literal 'XMLR' as MSVC packs it
constexpr int kMarkedTrack = -99;

std::mutex& LogMutex() {
    static std::mutex mutex;
    return mutex;
}

std::wstring SpotLogPath() {
    wchar_t temp[MAX_PATH] = {};
    const DWORD n = GetTempPathW(MAX_PATH, temp);
    std::wstring path = n > 0 ? std::wstring(temp, n) : L".\\";
    path += L"HarkenSearch_pt_spot.log";
    return path;
}

void SpotLog(const wchar_t* fmt, ...) {
    wchar_t msg[1400] = {};
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(msg, _countof(msg), _TRUNCATE, fmt, args);
    va_end(args);

    AppendDiagLogF(L"%s", msg);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[1600] = {};
    swprintf_s(line, L"[%02u:%02u:%02u.%03u] %s\r\n",
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    const std::string utf8 = WideToUtf8(line);
    std::lock_guard<std::mutex> lock(LogMutex());
    const std::wstring path = SpotLogPath();
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"ab") != 0 || !file) return;
    fwrite(utf8.data(), 1, utf8.size(), file);
    fclose(file);
}

void AppendXmlText(std::string& out, const std::string& text) {
    for (unsigned char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += static_cast<char>(c);
    }
}

std::string ClipNameFromPath(const std::string& pathUtf8) {
    const std::wstring wide = Utf8ToWide(pathUtf8);
    const size_t slash = wide.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? wide : wide.substr(slash + 1);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.resize(dot);
    if (name.empty()) name = L"Audio";
    return WideToUtf8(name);
}

std::string NormalizePath(const std::string& pathUtf8) {
    std::string path = pathUtf8;
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}

bool ReadU16(const unsigned char* p, std::uint16_t& out) {
    out = static_cast<std::uint16_t>(p[0] | (p[1] << 8));
    return true;
}

bool ReadU32(const unsigned char* p, std::uint32_t& out) {
    out = static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
    return true;
}

std::wstring ProcessImageName(HWND hwnd) {
    if (!hwnd) return L"";
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return L"";
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return L"pid=" + std::to_wstring(pid) + L" open-failed";
    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    const BOOL ok = QueryFullProcessImageNameW(process, 0, path, &size);
    CloseHandle(process);
    if (!ok) return L"pid=" + std::to_wstring(pid);
    const wchar_t* slash = wcsrchr(path, L'\\');
    return slash ? slash + 1 : path;
}

DWORD IntegrityRid(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return 0;
    DWORD bytes = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &bytes);
    std::vector<unsigned char> buffer(bytes ? bytes : 1);
    DWORD rid = 0;
    if (GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), bytes, &bytes)) {
        auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer.data());
        if (label->Label.Sid) {
            rid = *GetSidSubAuthority(label->Label.Sid, *GetSidSubAuthorityCount(label->Label.Sid) - 1);
        }
    }
    CloseHandle(token);
    return rid;
}

bool IsProToolsProcess(HWND hwnd) {
    const std::wstring name = ProcessImageName(hwnd);
    return _wcsicmp(name.c_str(), L"ProTools.exe") == 0;
}

}  // namespace

std::string BuildSpotRegionXml(const SpotFile& file) {
    std::string xml;
    xml.reserve(512 + file.pathUtf8.size() + file.clipNameUtf8.size());
    xml += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    xml += "<request>\n";
    xml += "    <action>spotRegion</action>\n";
    xml += "    <file>";
    AppendXmlText(xml, NormalizePath(file.pathUtf8));
    xml += "</file>\n";
    xml += "    <trackNum>";
    xml += std::to_string(file.trackNum);
    xml += "</trackNum>\n";
    xml += "    <frameFormat>0</frameFormat>\n";
    xml += "    <trackOffset>";
    xml += std::to_string(file.trackOffset);
    xml += "</trackOffset>\n";
    xml += "    <sampleLoc>";
    xml += std::to_string(file.sampleLoc);
    xml += "</sampleLoc>\n";
    xml += "    <stream>";
    xml += std::to_string(file.stream);
    xml += "</stream>\n";
    xml += "    <region>\n";
    xml += "        <start>";
    xml += std::to_string(file.startSample);
    xml += "</start>\n";
    xml += "        <stop>";
    xml += std::to_string(file.stopSample);
    xml += "</stop>\n";
    xml += "        <name>";
    AppendXmlText(xml, file.clipNameUtf8);
    xml += "</name>\n";
    xml += "    </region>\n";
    xml += "</request>\n";
    return xml;
}

bool TryReadWavFrameCount(const std::wstring& path, std::uint64_t& framesOut) {
    framesOut = 0;
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;
    unsigned char header[12] = {};
    in.read(reinterpret_cast<char*>(header), 12);
    if (in.gcount() != 12) return false;
    if (std::memcmp(header, "RIFF", 4) != 0 && std::memcmp(header, "RF64", 4) != 0) return false;
    if (std::memcmp(header + 8, "WAVE", 4) != 0) return false;

    std::uint16_t blockAlign = 0;
    std::uint64_t dataBytes = 0;
    bool sawFmt = false;
    bool sawData = false;
    while (in && !(sawFmt && sawData)) {
        unsigned char chunk[8] = {};
        in.read(reinterpret_cast<char*>(chunk), 8);
        if (in.gcount() != 8) break;
        std::uint32_t size = 0;
        ReadU32(chunk + 4, size);
        const std::streamoff payload = static_cast<std::streamoff>(size);
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
            unsigned char fmt[16] = {};
            in.read(reinterpret_cast<char*>(fmt), 16);
            if (in.gcount() != 16) return false;
            ReadU16(fmt + 12, blockAlign);
            sawFmt = blockAlign != 0;
            const std::streamoff rest = payload - 16;
            if (rest > 0) in.seekg(rest, std::ios::cur);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            dataBytes = size;
            sawData = true;
            break;
        } else {
            in.seekg(payload, std::ios::cur);
        }
        if (size & 1u) in.seekg(1, std::ios::cur);
    }
    if (!sawFmt || !sawData || blockAlign == 0 || dataBytes == 0) return false;
    framesOut = dataBytes / blockAlign;
    return framesOut > 0;
}

bool CursorIsOverProTools() {
    return ProToolsRootUnderCursor() != nullptr;
}

HWND ProToolsRootUnderCursor() {
    POINT pt{};
    if (!GetCursorPos(&pt)) return nullptr;
    HWND hwnd = WindowFromPoint(pt);
    if (!hwnd) return nullptr;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) root = hwnd;
    wchar_t className[128] = {};
    GetClassNameW(root, className, 128);
    if (wcscmp(className, L"DigiAppWndClass") == 0) return root;
    if (IsProToolsProcess(root)) return root;
    return nullptr;
}

bool SpotWindowAvailable() {
    return FindWindowW(L"ptOpenWindowClass", L"ptOpenWindow") != nullptr;
}

void LogDragReleaseDecision() {
    POINT pt{};
    GetCursorPos(&pt);
    HWND child = WindowFromPoint(pt);
    HWND root = child ? GetAncestor(child, GA_ROOT) : nullptr;
    if (!root) root = child;
    wchar_t childClass[128] = {};
    wchar_t rootClass[128] = {};
    if (child) GetClassNameW(child, childClass, 128);
    if (root) GetClassNameW(root, rootClass, 128);
    const HWND spot = FindWindowW(L"ptOpenWindowClass", L"ptOpenWindow");
    const DWORD spotErr = GetLastError();
    const bool over = root && (wcscmp(rootClass, L"DigiAppWndClass") == 0 || IsProToolsProcess(root));
    DWORD selfRid = IntegrityRid(GetCurrentProcess());
    DWORD ptRid = 0;
    if (spot) {
        DWORD pid = 0;
        GetWindowThreadProcessId(spot, &pid);
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (process) {
            ptRid = IntegrityRid(process);
            CloseHandle(process);
        }
    }
    SpotLog(L"release cursor=(%ld,%ld) child=%p class=%s root=%p class=%s proc=%s overPT=%d spotHwnd=%p spotGle=%lu selfIl=0x%X ptIl=0x%X",
            pt.x, pt.y, child, childClass, root, rootClass, ProcessImageName(root).c_str(),
            over ? 1 : 0, spot, spotErr, selfRid, ptRid);
}

bool SendSpotRegion(const SpotFile& file) {
    if (file.pathUtf8.empty() || file.stopSample <= file.startSample) {
        SpotLog(L"send skipped empty=%d start=%llu stop=%llu",
                file.pathUtf8.empty() ? 1 : 0,
                static_cast<unsigned long long>(file.startSample),
                static_cast<unsigned long long>(file.stopSample));
        return false;
    }
    HWND spotWindow = FindWindowW(L"ptOpenWindowClass", L"ptOpenWindow");
    if (!spotWindow) {
        SpotLog(L"send aborted FindWindow failed gle=%lu", GetLastError());
        return false;
    }
    const std::string xml = BuildSpotRegionXml(file);
    COPYDATASTRUCT copy{};
    copy.dwData = kXmlrData;
    copy.cbData = static_cast<DWORD>(xml.size() + 1);
    copy.lpData = const_cast<char*>(xml.c_str());
    SetLastError(0);
    const LRESULT result = SendMessageW(spotWindow, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&copy));
    const DWORD gle = GetLastError();
    std::wstring preview = Utf8ToWide(xml.substr(0, 180));
    SpotLog(L"WM_COPYDATA hwnd=%p cb=%lu result=%lld gle=%lu stop=%llu preview=%s",
            spotWindow, copy.cbData, static_cast<long long>(result), gle,
            static_cast<unsigned long long>(file.stopSample), preview.c_str());
    return result != 0;
}


struct PcmWav {
    int format = 0;
    int channels = 0;
    int bits = 0;
    int rate = 0;
    std::uint64_t frames = 0;
    std::uint64_t dataOffset = 0;
};

bool ReadPcmWav(const std::wstring& path, PcmWav& out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;
    unsigned char header[12] = {};
    in.read(reinterpret_cast<char*>(header), 12);
    if (in.gcount() != 12) return false;
    if (std::memcmp(header, "RIFF", 4) != 0 || std::memcmp(header + 8, "WAVE", 4) != 0) return false;
    bool sawFmt = false;
    bool sawData = false;
    while (in && !(sawFmt && sawData)) {
        unsigned char chunk[8] = {};
        in.read(reinterpret_cast<char*>(chunk), 8);
        if (in.gcount() != 8) break;
        std::uint32_t size = 0;
        ReadU32(chunk + 4, size);
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
            unsigned char fmt[16] = {};
            in.read(reinterpret_cast<char*>(fmt), 16);
            if (in.gcount() != 16) return false;
            std::uint16_t format = 0;
            std::uint16_t channels = 0;
            std::uint32_t rate = 0;
            std::uint16_t bits = 0;
            ReadU16(fmt, format);
            ReadU16(fmt + 2, channels);
            ReadU32(fmt + 4, rate);
            ReadU16(fmt + 14, bits);
            out.format = format;
            out.channels = channels;
            out.rate = static_cast<int>(rate);
            out.bits = bits;
            sawFmt = channels > 0 && rate > 0 && bits > 0;
            const std::streamoff rest = static_cast<std::streamoff>(size) - 16;
            if (rest > 0) in.seekg(rest, std::ios::cur);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            out.dataOffset = static_cast<std::uint64_t>(in.tellg());
            out.frames = 0;
            if (sawFmt && out.bits % 8 == 0) {
                const int block = (out.bits / 8) * out.channels;
                if (block > 0) out.frames = size / static_cast<std::uint32_t>(block);
            }
            sawData = out.frames > 0;
            break;
        } else {
            in.seekg(static_cast<std::streamoff>(size), std::ios::cur);
        }
        if (size & 1u) in.seekg(1, std::ios::cur);
    }
    return sawFmt && sawData;
}

std::int32_t ReadSignedSample(const unsigned char* p, int bits) {
    if (bits == 16) {
        return static_cast<std::int16_t>(p[0] | (p[1] << 8));
    }
    if (bits == 24) {
        std::int32_t value = p[0] | (p[1] << 8) | (p[2] << 16);
        if (value & 0x800000) value |= ~0xFFFFFF;
        return value;
    }
    return static_cast<std::int32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

void WriteSignedSample(unsigned char* p, int bits, std::int32_t value) {
    if (bits == 16) {
        if (value > 32767) value = 32767;
        if (value < -32768) value = -32768;
        p[0] = static_cast<unsigned char>(value);
        p[1] = static_cast<unsigned char>(value >> 8);
        return;
    }
    if (bits == 24) {
        if (value > 8388607) value = 8388607;
        if (value < -8388608) value = -8388608;
        p[0] = static_cast<unsigned char>(value);
        p[1] = static_cast<unsigned char>(value >> 8);
        p[2] = static_cast<unsigned char>(value >> 16);
        return;
    }
    p[0] = static_cast<unsigned char>(value);
    p[1] = static_cast<unsigned char>(value >> 8);
    p[2] = static_cast<unsigned char>(value >> 16);
    p[3] = static_cast<unsigned char>(value >> 24);
}

bool DownmixToMonoFile(const std::wstring& src, const PcmWav& wav, std::wstring& dest) {
    if (wav.format != 1 || wav.channels < 2) return false;
    if (wav.bits != 16 && wav.bits != 24 && wav.bits != 32) return false;
    dest = src;
    const size_t dot = dest.find_last_of(L'.');
    if (dot == std::wstring::npos) dest += L"_ptmono.wav";
    else dest.insert(dot, L"_ptmono");
    std::ifstream in(src.c_str(), std::ios::binary);
    std::ofstream out(dest.c_str(), std::ios::binary | std::ios::trunc);
    if (!in || !out) return false;
    const int bytesPerSample = wav.bits / 8;
    const int block = bytesPerSample * wav.channels;
    const auto dataBytes = static_cast<std::uint32_t>(wav.frames * static_cast<std::uint64_t>(bytesPerSample));
    const std::uint32_t riffSize = 36u + dataBytes;
    auto put16 = [&](std::uint16_t value) {
        unsigned char b[2] = {static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8)};
        out.write(reinterpret_cast<char*>(b), 2);
    };
    auto put32 = [&](std::uint32_t value) {
        unsigned char b[4] = {
            static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8),
            static_cast<unsigned char>(value >> 16), static_cast<unsigned char>(value >> 24)};
        out.write(reinterpret_cast<char*>(b), 4);
    };
    out.write("RIFF", 4);
    put32(riffSize);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    put32(16);
    put16(1);
    put16(1);
    put32(static_cast<std::uint32_t>(wav.rate));
    put32(static_cast<std::uint32_t>(wav.rate * bytesPerSample));
    put16(static_cast<std::uint16_t>(bytesPerSample));
    put16(static_cast<std::uint16_t>(wav.bits));
    out.write("data", 4);
    put32(dataBytes);
    in.seekg(static_cast<std::streamoff>(wav.dataOffset));
    std::vector<unsigned char> frame(static_cast<size_t>(block));
    std::vector<unsigned char> mono(static_cast<size_t>(bytesPerSample));
    for (std::uint64_t frameIndex = 0; frameIndex < wav.frames; ++frameIndex) {
        in.read(reinterpret_cast<char*>(frame.data()), block);
        if (in.gcount() != block) return false;
        std::int64_t sum = 0;
        for (int channel = 0; channel < wav.channels; ++channel) {
            sum += ReadSignedSample(frame.data() + channel * bytesPerSample, wav.bits);
        }
        WriteSignedSample(mono.data(), wav.bits, static_cast<std::int32_t>(sum / wav.channels));
        out.write(reinterpret_cast<char*>(mono.data()), bytesPerSample);
    }
    return static_cast<bool>(out);
}


namespace {

void AppendVarint(std::vector<unsigned char>& out, unsigned value) {
    while (value > 0x7f) {
        out.push_back(static_cast<unsigned char>((value & 0x7f) | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<unsigned char>(value));
}

void AppendBytes(std::vector<unsigned char>& out, const void* data, size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

std::string JsonEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char ch : text) {
        switch (ch) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buf[8];
                sprintf_s(buf, "\\u%04x", ch);
                out += buf;
            } else {
                out += static_cast<char>(ch);
            }
            break;
        }
    }
    return out;
}

void AppendUtf8(std::string& out, unsigned codePoint) {
    if (codePoint < 0x80) {
        out += static_cast<char>(codePoint);
    } else if (codePoint < 0x800) {
        out += static_cast<char>(0xC0 | (codePoint >> 6));
        out += static_cast<char>(0x80 | (codePoint & 0x3F));
    } else {
        out += static_cast<char>(0xE0 | ((codePoint >> 12) & 0x0F));
        out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codePoint & 0x3F));
    }
}

int HexValue(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

bool ExtractJsonString(const std::string& json, const char* key, std::string& value) {
    const std::string token = std::string("\"") + key + "\"";
    const size_t keyPos = json.find(token);
    if (keyPos == std::string::npos) return false;
    const size_t colon = json.find(':', keyPos + token.size());
    if (colon == std::string::npos) return false;
    const size_t quote = json.find('"', colon + 1);
    if (quote == std::string::npos) return false;
    std::string out;
    bool escaped = false;
    for (size_t index = quote + 1; index < json.size(); ++index) {
        const char ch = json[index];
        if (escaped) {
            escaped = false;
            if (ch == 'n') out += '\n';
            else if (ch == 'r') out += '\r';
            else if (ch == 't') out += '\t';
            else if (ch == 'u' && index + 4 < json.size()) {
                int code = 0;
                for (int nibble = 0; nibble < 4; ++nibble) {
                    const int digit = HexValue(json[index + 1 + nibble]);
                    if (digit < 0) return false;
                    code = (code << 4) | digit;
                }
                index += 4;
                AppendUtf8(out, static_cast<unsigned>(code));
            } else {
                out += ch;
            }
            continue;
        }
        if (ch == '\\') { escaped = true; continue; }
        if (ch == '"') { value = std::move(out); return true; }
        out += ch;
    }
    return false;
}

std::string TrimAscii(const std::string& text) {
    size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
    size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
    return text.substr(begin, end - begin);
}

bool IsSampleNumber(const std::string& text) {
    const std::string trimmed = TrimAscii(text);
    if (trimmed.empty()) return false;
    for (unsigned char ch : trimmed) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

std::wstring LogPreview(const std::string& text) {
    std::string slice = text.size() > 220 ? text.substr(0, 220) : text;
    for (char& ch : slice) {
        const auto raw = static_cast<unsigned char>(ch);
        if (raw < 32 || raw > 126) ch = '.';
    }
    return Utf8ToWide(slice);
}

bool CommandFailed(const std::string& response, std::string& message) {
    message.clear();
    if (!ExtractJsonString(response, "command_error_message", message)) return false;
    return !message.empty();
}

bool ParseHtmlColor(const std::string& text, int& red, int& green, int& blue);

struct ParsedTrack {
    std::string name;
    std::string type;
    std::string format;
    std::string selected;
    std::string hidden;
    int red = 0;
    int green = 0;
    int blue = 0;
    bool hasColor = false;
};

void ParseTrackObjects(const std::string& json, std::vector<ParsedTrack>& tracks) {
    const size_t listPos = json.find("\"track_list\"");
    if (listPos == std::string::npos) return;
    size_t cursor = json.find('[', listPos);
    if (cursor == std::string::npos) return;
    ++cursor;
    while (cursor < json.size()) {
        while (cursor < json.size() && (json[cursor] == ' ' || json[cursor] == '\n' || json[cursor] == '\r' || json[cursor] == '\t' || json[cursor] == ',')) ++cursor;
        if (cursor >= json.size() || json[cursor] == ']') break;
        if (json[cursor] != '{') { ++cursor; continue; }
        const size_t start = cursor;
        int depth = 0;
        bool inString = false;
        bool escaped = false;
        for (; cursor < json.size(); ++cursor) {
            const char ch = json[cursor];
            if (inString) {
                if (escaped) escaped = false;
                else if (ch == '\\') escaped = true;
                else if (ch == '"') inString = false;
                continue;
            }
            if (ch == '"') inString = true;
            else if (ch == '{') ++depth;
            else if (ch == '}') {
                --depth;
                if (depth == 0) { ++cursor; break; }
            }
        }
        const std::string object = json.substr(start, cursor - start);
        ParsedTrack track;
        ExtractJsonString(object, "name", track.name);
        ExtractJsonString(object, "type", track.type);
        ExtractJsonString(object, "format", track.format);
        ExtractJsonString(object, "is_selected", track.selected);
        ExtractJsonString(object, "is_hidden", track.hidden);
        std::string color;
        if (ExtractJsonString(object, "color", color)) track.hasColor = ParseHtmlColor(color, track.red, track.green, track.blue);
        if (!track.name.empty() && !track.type.empty()) tracks.push_back(std::move(track));
    }
}

class PtslClient {
public:
    PtslClient() : socket_(INVALID_SOCKET), nextStream_(1), dead_(false) {}
    ~PtslClient() { Close(); }
    bool Connect();
    bool Call(int command, const std::string& json, const std::string& sessionId, std::string& response, int timeoutMs, int version = 1);
    void Close();
private:
    struct Frame {
        int type = 0;
        int flags = 0;
        int stream = 0;
        std::vector<unsigned char> payload;
    };
    bool SendAll(const unsigned char* data, size_t size);
    bool SendFrame(int type, int flags, int stream, const std::vector<unsigned char>& payload);
    bool ReadFrame(Frame& frame, int timeoutMs);
    bool TryParse(Frame& frame);
    void HandleControl(const Frame& frame);
    SOCKET socket_;
    int nextStream_;
    bool dead_;
    std::vector<unsigned char> buffer_;
};

bool EnsureWinsock() {
    static bool ready = false;
    if (ready) return true;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
    ready = true;
    return true;
}

std::string PtslLoopbackHostPort() {
    in_addr loopback{};
    loopback.s_addr = htonl(INADDR_LOOPBACK);
    char host[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &loopback, host, sizeof(host))) return "localhost:31416";
    return std::string(host) + ":31416";
}

std::vector<unsigned char> GrpcHeaders() {
    std::vector<unsigned char> out;
    out.push_back(0x83);
    out.push_back(0x86);
    const auto literal = [&](int index, const char* value) {
        const size_t length = std::strlen(value);
        if (index < 15) out.push_back(static_cast<unsigned char>(index));
        else {
            out.push_back(0x0f);
            AppendVarint(out, static_cast<unsigned>(index - 15));
        }
        out.push_back(static_cast<unsigned char>(length));
        AppendBytes(out, value, length);
    };
    literal(4, "/ptsl.PTSL/SendGrpcRequest");
    const std::string authority = PtslLoopbackHostPort();
    literal(1, authority.c_str());
    literal(31, "application/grpc");
    out.push_back(0x00);
    out.push_back(2);
    AppendBytes(out, "te", 2);
    out.push_back(8);
    AppendBytes(out, "trailers", 8);
    return out;
}

std::vector<unsigned char> GrpcBody(int command, const std::string& json, const std::string& sessionId, int version) {
    std::vector<unsigned char> header;
    AppendVarint(header, (2u << 3));
    AppendVarint(header, static_cast<unsigned>(command));
    AppendVarint(header, (3u << 3));
    AppendVarint(header, static_cast<unsigned>(version > 0 ? version : 1));
    AppendVarint(header, (4u << 3) | 2u);
    AppendVarint(header, static_cast<unsigned>(sessionId.size()));
    AppendBytes(header, sessionId.data(), sessionId.size());

    std::vector<unsigned char> request;
    AppendVarint(request, (1u << 3) | 2u);
    AppendVarint(request, static_cast<unsigned>(header.size()));
    AppendBytes(request, header.data(), header.size());
    AppendVarint(request, (2u << 3) | 2u);
    AppendVarint(request, static_cast<unsigned>(json.size()));
    AppendBytes(request, json.data(), json.size());

    std::vector<unsigned char> body(5 + request.size());
    body[0] = 0;
    const unsigned length = static_cast<unsigned>(request.size());
    body[1] = static_cast<unsigned char>((length >> 24) & 0xff);
    body[2] = static_cast<unsigned char>((length >> 16) & 0xff);
    body[3] = static_cast<unsigned char>((length >> 8) & 0xff);
    body[4] = static_cast<unsigned char>(length & 0xff);
    std::memcpy(body.data() + 5, request.data(), request.size());
    return body;
}


bool PtslClient::SendAll(const unsigned char* data, size_t size) {
    size_t sent = 0;
    while (sent < size) {
        const int chunk = static_cast<int>((std::min)(size - sent, static_cast<size_t>(1 << 20)));
        const int wrote = send(socket_, reinterpret_cast<const char*>(data + sent), chunk, 0);
        if (wrote <= 0) return false;
        sent += static_cast<size_t>(wrote);
    }
    return true;
}

bool PtslClient::SendFrame(int type, int flags, int stream, const std::vector<unsigned char>& payload) {
    if (payload.size() > 0xffffff) return false;
    unsigned char head[9];
    const unsigned length = static_cast<unsigned>(payload.size());
    head[0] = static_cast<unsigned char>((length >> 16) & 0xff);
    head[1] = static_cast<unsigned char>((length >> 8) & 0xff);
    head[2] = static_cast<unsigned char>(length & 0xff);
    head[3] = static_cast<unsigned char>(type);
    head[4] = static_cast<unsigned char>(flags);
    const unsigned streamId = static_cast<unsigned>(stream) & 0x7fffffffu;
    head[5] = static_cast<unsigned char>((streamId >> 24) & 0xff);
    head[6] = static_cast<unsigned char>((streamId >> 16) & 0xff);
    head[7] = static_cast<unsigned char>((streamId >> 8) & 0xff);
    head[8] = static_cast<unsigned char>(streamId & 0xff);
    if (!SendAll(head, 9)) return false;
    return payload.empty() || SendAll(payload.data(), payload.size());
}

bool PtslClient::TryParse(Frame& frame) {
    if (buffer_.size() < 9) return false;
    const unsigned length = (static_cast<unsigned>(buffer_[0]) << 16) |
                            (static_cast<unsigned>(buffer_[1]) << 8) |
                            static_cast<unsigned>(buffer_[2]);
    if (length > 2u * 1024u * 1024u) { dead_ = true; return false; }
    if (buffer_.size() < 9u + length) return false;
    frame.type = buffer_[3];
    frame.flags = buffer_[4];
    frame.stream = (static_cast<int>(buffer_[5]) << 24) | (static_cast<int>(buffer_[6]) << 16) |
                   (static_cast<int>(buffer_[7]) << 8) | static_cast<int>(buffer_[8]);
    frame.stream &= 0x7fffffff;
    frame.payload.assign(buffer_.begin() + 9, buffer_.begin() + 9 + static_cast<std::ptrdiff_t>(length));
    buffer_.erase(buffer_.begin(), buffer_.begin() + 9 + static_cast<std::ptrdiff_t>(length));
    return true;
}

bool PtslClient::ReadFrame(Frame& frame, int timeoutMs) {
    if (dead_ || socket_ == INVALID_SOCKET) return false;
    const DWORD started = GetTickCount();
    for (;;) {
        if (TryParse(frame)) return true;
        if (dead_) return false;
        const int elapsed = static_cast<int>(GetTickCount() - started);
        const int remain = timeoutMs - elapsed;
        if (remain <= 0) return false;
        fd_set readers;
        FD_ZERO(&readers);
        FD_SET(socket_, &readers);
        timeval wait{};
        wait.tv_sec = remain / 1000;
        wait.tv_usec = (remain % 1000) * 1000;
        const int ready = select(0, &readers, nullptr, nullptr, &wait);
        if (ready <= 0) return false;
        unsigned char temp[8192];
        const int got = recv(socket_, reinterpret_cast<char*>(temp), sizeof(temp), 0);
        if (got <= 0) return false;
        buffer_.insert(buffer_.end(), temp, temp + got);
        if (buffer_.size() > 8u * 1024u * 1024u) { dead_ = true; return false; }
    }
}

void PtslClient::HandleControl(const Frame& frame) {
    if (frame.type == 4 && (frame.flags & 0x1) == 0) {
        SendFrame(4, 0x1, 0, {});
    } else if (frame.type == 6 && (frame.flags & 0x1) == 0) {
        SendFrame(6, 0x1, 0, frame.payload);
    }
}

void PtslClient::Close() {
    if (socket_ != INVALID_SOCKET) {
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }
    buffer_.clear();
    nextStream_ = 1;
    dead_ = false;
}

bool PtslClient::Connect() {
    Close();
    if (!EnsureWinsock()) return false;
    socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_ == INVALID_SOCKET) return false;
    u_long nonblock = 1;
    ioctlsocket(socket_, FIONBIO, &nonblock);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(31416);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int result = connect(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    if (result != 0 && WSAGetLastError() != WSAEWOULDBLOCK) { Close(); return false; }
    fd_set writers;
    FD_ZERO(&writers);
    FD_SET(socket_, &writers);
    timeval wait{};
    wait.tv_sec = 2;
    if (select(0, nullptr, &writers, nullptr, &wait) <= 0) { Close(); return false; }
    int socketError = 0;
    int errorSize = sizeof(socketError);
    getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socketError), &errorSize);
    if (socketError != 0) { Close(); return false; }
    nonblock = 0;
    ioctlsocket(socket_, FIONBIO, &nonblock);

    static const char preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    if (!SendAll(reinterpret_cast<const unsigned char*>(preface), sizeof(preface) - 1)) { Close(); return false; }
    std::vector<unsigned char> settings(12);
    settings[1] = 4;
    settings[2] = 0x01;
    settings[7] = 5;
    settings[9] = 0x10;
    if (!SendFrame(4, 0, 0, settings)) { Close(); return false; }
    const unsigned increment = 16777216u - 65535u;
    std::vector<unsigned char> window(4);
    window[0] = static_cast<unsigned char>((increment >> 24) & 0x7f);
    window[1] = static_cast<unsigned char>((increment >> 16) & 0xff);
    window[2] = static_cast<unsigned char>((increment >> 8) & 0xff);
    window[3] = static_cast<unsigned char>(increment & 0xff);
    if (!SendFrame(8, 0, 0, window)) { Close(); return false; }

    bool sawSettings = false;
    const DWORD started = GetTickCount();
    while (static_cast<int>(GetTickCount() - started) < 2000) {
        Frame frame;
        if (!ReadFrame(frame, 2000)) break;
        HandleControl(frame);
        if (frame.type == 4) sawSettings = true;
        if (sawSettings) break;
    }
    if (!sawSettings) { Close(); return false; }
    return true;
}

bool PtslClient::Call(int command, const std::string& json, const std::string& sessionId, std::string& response, int timeoutMs, int version) {
    if (socket_ == INVALID_SOCKET || dead_) return false;
    const int stream = nextStream_;
    nextStream_ += 2;
    if (!SendFrame(1, 0x4, stream, GrpcHeaders())) return false;
    if (!SendFrame(0, 0x1, stream, GrpcBody(command, json, sessionId, version))) return false;
    std::string data;
    const DWORD started = GetTickCount();
    while (static_cast<int>(GetTickCount() - started) < timeoutMs) {
        Frame frame;
        const int remain = timeoutMs - static_cast<int>(GetTickCount() - started);
        if (!ReadFrame(frame, remain > 0 ? remain : 1)) return false;
        if (frame.type == 4 || frame.type == 6) HandleControl(frame);
        if (frame.type == 7) return false;
        if (frame.type == 3 && frame.stream == stream) return false;
        if (frame.stream != stream) continue;
        if (frame.type == 0) data.append(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
        if ((frame.flags & 0x1) != 0) {
            response.swap(data);
            return true;
        }
    }
    return false;
}

bool QueryInterleaved(PtslClient& client, const std::string& sessionId, bool& interleaved) {
    std::string response;
    if (!client.Call(37, "", sessionId, response, 4000)) return false;
    if (response.find("\"current_setting\":true") != std::string::npos ||
        response.find("\"current_setting\": true") != std::string::npos) {
        interleaved = true;
        return true;
    }
    if (response.find("\"current_setting\":false") != std::string::npos ||
        response.find("\"current_setting\": false") != std::string::npos) {
        interleaved = false;
        return true;
    }
    return false;
}

bool QuerySelectedAudioTracks(PtslClient& client, const std::string& sessionId, std::vector<std::string>& names) {
    names.clear();
    std::string response;
    const char* request =
        "{\"track_filter_list\":[{\"filter\":\"All\",\"is_inverted\":false}],"
        "\"is_filter_list_additive\":true,\"pagination_request\":{\"limit\":0,\"offset\":0}}";
    if (!client.Call(3, request, sessionId, response, 8000)) return false;
    std::vector<ParsedTrack> tracks;
    ParseTrackObjects(response, tracks);
    for (const ParsedTrack& track : tracks) {
        if (track.type == "TT_Audio" && track.selected == "SetExplicitly") names.push_back(track.name);
    }
    std::wstring joined;
    for (size_t index = 0; index < names.size(); ++index) {
        if (index) joined += L", ";
        joined += Utf8ToWide(names[index]);
    }
    SpotLog(L"ptsl tracks=%d selected=%d names=%s", static_cast<int>(tracks.size()), static_cast<int>(names.size()), joined.c_str());
    return true;
}

bool QuerySampleLocation(PtslClient& client, const std::string& sessionId, std::string& sample) {
    sample = "0";
    std::string response;
    if (!client.Call(82, "{\"time_scale\":\"Samples\"}", sessionId, response, 4000)) return false;
    std::string playStart;
    std::string inTime;
    ExtractJsonString(response, "play_start_marker_time", playStart);
    ExtractJsonString(response, "in_time", inTime);
    if (IsSampleNumber(playStart)) sample = TrimAscii(playStart);
    else if (IsSampleNumber(inTime)) sample = TrimAscii(inTime);
    return true;
}

bool PlaceOnSelectedTracks(PtslClient& client, const std::string& sessionId,
                           const std::vector<std::string>& trackNames,
                           const std::wstring& path, const std::string& sample) {
    std::string names = "[";
    for (size_t index = 0; index < trackNames.size(); ++index) {
        if (index) names += ',';
        names += "\"" + JsonEscape(trackNames[index]) + "\"";
    }
    names += "]";
    const std::string selectJson =
        "{\"track_names\":" + names +
        ",\"selection_mode\":\"SM_Replace\",\"pagination_request\":{\"limit\":0,\"offset\":0}}";
    std::string response;
    std::string error;
    if (!client.Call(73, selectJson, sessionId, response, 4000) || CommandFailed(response, error)) {
        SpotLog(L"ptsl select failed %s", error.empty() ? LogPreview(response).c_str() : Utf8ToWide(error).c_str());
        return false;
    }
    const std::string fileJson = JsonEscape(WideToUtf8(path));
    const std::string sampleJson = JsonEscape(sample);
    const std::string importJson =
        "{\"import_type\":\"Audio\",\"audio_data\":{\"file_list\":[\"" + fileJson +
        "\"],\"audio_operations\":\"ConvertAudio\",\"destination\":\"MD_ClipList\",\"location\":\"ML_Spot\","
        "\"audio_destination\":\"MD_ClipList\",\"audio_location\":\"ML_Spot\",\"location_data\":{"
        "\"location_type\":\"Start\",\"location_options\":\"Samples\",\"location_value\":\"" + sampleJson + "\"}}}";
    response.clear();
    error.clear();
    if (!client.Call(2, importJson, sessionId, response, 20000) || CommandFailed(response, error)) {
        SpotLog(L"ptsl import failed %s", error.empty() ? LogPreview(response).c_str() : Utf8ToWide(error).c_str());
        return false;
    }
    response.clear();
    error.clear();
    if (!client.Call(73, selectJson, sessionId, response, 4000) || CommandFailed(response, error)) {
        SpotLog(L"ptsl reselect failed %s", error.empty() ? LogPreview(response).c_str() : Utf8ToWide(error).c_str());
        return false;
    }
    const std::string spotJson =
        "{\"location_data\":{\"location_type\":\"Start\",\"location_options\":\"Samples\",\"location_value\":\"" +
        sampleJson + "\"}}";
    response.clear();
    error.clear();
    if (!client.Call(29, spotJson, sessionId, response, 8000) || CommandFailed(response, error)) {
        SpotLog(L"ptsl spot failed %s", error.empty() ? LogPreview(response).c_str() : Utf8ToWide(error).c_str());
        return false;
    }
    return true;
}

bool SendClipListFallback(const std::wstring& path, std::uint64_t frames, const std::string& clipName) {
    SpotFile file;
    file.pathUtf8 = WideToUtf8(path);
    file.clipNameUtf8 = clipName;
    file.startSample = 0;
    file.stopSample = frames;
    file.trackNum = kMarkedTrack;
    file.sampleLoc = 0;
    file.trackOffset = 0;
    file.stream = 0;
    return SendSpotRegion(file);
}


struct CapturedWindow {
    RECT screen{};
    int width = 0;
    int height = 0;
    std::vector<unsigned char> bgra;
};

struct TimelineLayout {
    RECT timeline{};
    RECT ruler{};
    RECT edit{};
    bool hasTimeline = false;
    bool hasRuler = false;
    bool hasEdit = false;
};

struct ColorBlob {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    bool used = false;
};

struct TrackLane {
    ParsedTrack track;
    int top = 0;
    int bottom = 0;
};

int IAbs(int value) {
    return value < 0 ? -value : value;
}

bool ParseHtmlColor(const std::string& text, int& red, int& green, int& blue) {
    std::string hex;
    hex.reserve(text.size());
    for (char ch : text) {
        if (ch != '#') hex.push_back(ch);
    }
    if (hex.size() == 8) hex.erase(0, 2);
    if (hex.size() != 6) return false;
    const int r0 = HexValue(hex[0]);
    const int r1 = HexValue(hex[1]);
    const int g0 = HexValue(hex[2]);
    const int g1 = HexValue(hex[3]);
    const int b0 = HexValue(hex[4]);
    const int b1 = HexValue(hex[5]);
    if (r0 < 0 || r1 < 0 || g0 < 0 || g1 < 0 || b0 < 0 || b1 < 0) return false;
    red = r0 * 16 + r1;
    green = g0 * 16 + g1;
    blue = b0 * 16 + b1;
    return true;
}

int ChannelsForTrackFormat(const std::string& format) {
    if (format == "TF_Mono" || format == "TFormat_Mono") return 1;
    if (format == "TF_Stereo" || format == "TFormat_Stereo") return 2;
    if (format == "TF_LCR" || format == "TFormat_LCR" || format == "TF_2_1") return 3;
    if (format == "TF_LCRS" || format == "TF_Quad" || format == "TFormat_LCRS" || format == "TFormat_Quad") return 4;
    if (format == "TF_5_0") return 5;
    if (format == "TF_5_1" || format == "TF_6_0") return 6;
    if (format == "TF_6_1" || format == "TF_7_0" || format == "TF_7_0_SDDS") return 7;
    if (format == "TF_7_1" || format == "TF_7_1_SDDS") return 8;
    return 0;
}

bool TrackIsHidden(const ParsedTrack& track) {
    return track.hidden.find("Set") != std::string::npos;
}

bool ReadPixel(const CapturedWindow& image, int screenX, int screenY, int& red, int& green, int& blue) {
    const int x = screenX - image.screen.left;
    const int y = screenY - image.screen.top;
    if (x < 0 || y < 0 || x >= image.width || y >= image.height) return false;
    const size_t index = (static_cast<size_t>(y) * static_cast<size_t>(image.width) + static_cast<size_t>(x)) * 4u;
    blue = image.bgra[index];
    green = image.bgra[index + 1];
    red = image.bgra[index + 2];
    return true;
}

int PixelLuma(const CapturedWindow& image, int screenX, int screenY) {
    int red = 0;
    int green = 0;
    int blue = 0;
    if (!ReadPixel(image, screenX, screenY, red, green, blue)) return -1;
    return (red + green + blue) / 3;
}

bool CaptureWindow(HWND hwnd, CapturedWindow& out) {
    if (!hwnd || !GetWindowRect(hwnd, &out.screen)) return false;
    out.width = out.screen.right - out.screen.left;
    out.height = out.screen.bottom - out.screen.top;
    if (out.width <= 0 || out.height <= 0 || out.width > 10000 || out.height > 10000) return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = out.width;
    info.bmiHeader.biHeight = -out.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (screen) ReleaseDC(nullptr, screen);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        return false;
    }
    HDC memory = CreateCompatibleDC(nullptr);
    HGDIOBJ previous = SelectObject(memory, dib);
    const BOOL painted = PrintWindow(hwnd, memory, 2);
    SelectObject(memory, previous);
    DeleteDC(memory);
    if (!painted) {
        DeleteObject(dib);
        return false;
    }
    out.bgra.resize(static_cast<size_t>(out.width) * static_cast<size_t>(out.height) * 4u);
    std::memcpy(out.bgra.data(), bits, out.bgra.size());
    DeleteObject(dib);
    return true;
}

struct LayoutEnum {
    TimelineLayout* layout = nullptr;
};

BOOL CALLBACK EnumTimelineChild(HWND hwnd, LPARAM param) {
    auto* ctx = reinterpret_cast<LayoutEnum*>(param);
    wchar_t className[128] = {};
    wchar_t title[256] = {};
    GetClassNameW(hwnd, className, 128);
    GetWindowTextW(hwnd, title, 256);
    if (wcscmp(className, L"DigiOverlayClass") == 0 && wcsstr(title, L"TTimeScroller") != nullptr) {
        ctx->layout->hasTimeline = GetWindowRect(hwnd, &ctx->layout->timeline) != FALSE;
    } else if (wcscmp(className, L"DigiOverlayClass") == 0 && wcsstr(title, L"TRulerScroller") != nullptr) {
        ctx->layout->hasRuler = GetWindowRect(hwnd, &ctx->layout->ruler) != FALSE;
    } else if (wcscmp(className, L"DigiMDIWndClass") == 0 && wcsncmp(title, L"Edit:", 5) == 0) {
        ctx->layout->hasEdit = GetWindowRect(hwnd, &ctx->layout->edit) != FALSE;
    }
    return TRUE;
}

bool FindTimelineLayout(HWND root, TimelineLayout& layout) {
    LayoutEnum ctx{&layout};
    EnumChildWindows(root, EnumTimelineChild, reinterpret_cast<LPARAM>(&ctx));
    return layout.hasTimeline && layout.timeline.right > layout.timeline.left && layout.timeline.bottom > layout.timeline.top;
}

bool PointInRect(const POINT& point, const RECT& rect) {
    return point.x >= rect.left && point.x < rect.right && point.y >= rect.top && point.y < rect.bottom;
}

bool ColorNear(int red, int green, int blue, int targetRed, int targetGreen, int targetBlue) {
    return IAbs(red - targetRed) <= 16 && IAbs(green - targetGreen) <= 16 && IAbs(blue - targetBlue) <= 16;
}

std::vector<ColorBlob> FindColorBlobs(const CapturedWindow& image, const RECT& search, int targetRed, int targetGreen, int targetBlue) {
    struct Segment { int y; int x0; int x1; };
    std::vector<Segment> segments;
    for (int y = search.top; y < search.bottom; ++y) {
        int run = -1;
        for (int x = search.left; x < search.right; ++x) {
            int red = 0;
            int green = 0;
            int blue = 0;
            const bool hit = ReadPixel(image, x, y, red, green, blue) && ColorNear(red, green, blue, targetRed, targetGreen, targetBlue);
            if (hit) {
                if (run < 0) run = x;
            } else if (run >= 0) {
                const int width = x - run;
                if (width >= 8 && width <= 36) segments.push_back({y, run, x - 1});
                run = -1;
            }
        }
        if (run >= 0) { const int width = search.right - run; if (width >= 8 && width <= 36) segments.push_back({y, run, search.right - 1}); }
    }
    std::vector<ColorBlob> blobs;
    for (const Segment& segment : segments) {
        if (!blobs.empty()) {
            ColorBlob& last = blobs.back();
            const int overlap = (last.x1 < segment.x1 ? last.x1 : segment.x1) - (last.x0 > segment.x0 ? last.x0 : segment.x0);
            if (segment.y <= last.y1 + 2 && overlap >= 4) {
                if (segment.y > last.y1) last.y1 = segment.y;
                if (segment.x0 < last.x0) last.x0 = segment.x0;
                if (segment.x1 > last.x1) last.x1 = segment.x1;
                continue;
            }
        }
        ColorBlob blob;
        blob.x0 = segment.x0;
        blob.x1 = segment.x1;
        blob.y0 = segment.y;
        blob.y1 = segment.y;
        blobs.push_back(blob);
    }
    std::vector<ColorBlob> kept;
    for (const ColorBlob& blob : blobs) {
        const int height = blob.y1 - blob.y0 + 1;
        const int width = blob.x1 - blob.x0 + 1;
        if (height >= 8 && height <= 80 && width >= 8 && width <= 36) kept.push_back(blob);
    }
    return kept;
}

int TimelineRowLuma(const CapturedWindow& image, const RECT& timeline, int screenY) {
    const int x0 = timeline.left + 30;
    const int x1 = timeline.right - 30;
    if (x1 <= x0 || screenY < timeline.top || screenY >= timeline.bottom) return -1;
    int sum = 0;
    int count = 0;
    for (int x = x0; x <= x1; x += 6) {
        int red = 0;
        int green = 0;
        int blue = 0;
        if (!ReadPixel(image, x, screenY, red, green, blue)) continue;
        const int hi = red > green ? (red > blue ? red : blue) : (green > blue ? green : blue);
        const int lo = red < green ? (red < blue ? red : blue) : (green < blue ? green : blue);
        if (hi - lo > 30) continue;
        sum += (red + green + blue) / 3;
        ++count;
    }
    if (count < 6) return -1;
    return sum / count;
}

void ExpandLane(const CapturedWindow& image, const RECT& timeline, const ColorBlob& blob, int& top, int& bottom) {
    int sampleY = (blob.y0 + blob.y1) / 2;
    if (sampleY < timeline.top) sampleY = timeline.top;
    if (sampleY >= timeline.bottom) sampleY = timeline.bottom - 1;
    const int laneLuma = TimelineRowLuma(image, timeline, sampleY);
    top = sampleY;
    bottom = sampleY;
    if (laneLuma < 0) return;
    for (int y = sampleY - 1; y >= timeline.top; --y) {
        const int luma = TimelineRowLuma(image, timeline, y);
        if (luma < 0 || luma + 12 < laneLuma) break;
        top = y;
    }
    for (int y = sampleY + 1; y < timeline.bottom; ++y) {
        const int luma = TimelineRowLuma(image, timeline, y);
        if (luma < 0 || luma + 12 < laneLuma) break;
        bottom = y;
    }
}

bool QueryAudioTracks(PtslClient& client, const std::string& sessionId, std::vector<ParsedTrack>& tracks) {
    tracks.clear();
    std::string response;
    const char* request =
        "{\"track_filter_list\":[{\"filter\":\"All\",\"is_inverted\":false}],"
        "\"is_filter_list_additive\":true,\"pagination_request\":{\"limit\":0,\"offset\":0}}";
    if (!client.Call(3, request, sessionId, response, 8000, 2)) return false;
    std::vector<ParsedTrack> parsed;
    ParseTrackObjects(response, parsed);
    for (ParsedTrack& track : parsed) {
        if (track.type == "TT_Audio" && !TrackIsHidden(track) && track.hasColor && ChannelsForTrackFormat(track.format) > 0) {
            tracks.push_back(std::move(track));
        }
    }
    SpotLog(L"ptsl audio tracks=%d raw=%d", static_cast<int>(tracks.size()), static_cast<int>(parsed.size()));
    return true;
}

int FileChannelCount(const std::vector<std::string>& pathsUtf8, bool& same) {
    same = true;
    int channels = 0;
    for (const std::string& path : pathsUtf8) {
        PcmWav wav;
        const std::wstring wide = Utf8ToWide(NormalizePath(path));
        if (!ReadPcmWav(wide, wav) || wav.channels <= 0) {
            SpotLog(L"channel read failed path=%s", wide.c_str());
            same = false;
            return 0;
        }
        if (channels == 0) channels = wav.channels;
        else if (channels != wav.channels) same = false;
    }
    return channels;
}

bool BuildLanes(const CapturedWindow& image, const TimelineLayout& layout, const std::vector<ParsedTrack>& tracks, std::vector<TrackLane>& lanes) {
    lanes.clear();
    RECT search = layout.timeline;
    const int editLeft = layout.hasEdit ? layout.edit.left : image.screen.left;
    search.left = editLeft + 4;
    search.right = layout.timeline.left - 2;
    if (search.right <= search.left + 8) return false;

    std::vector<int> pending;
    for (int index = 0; index < static_cast<int>(tracks.size()); ++index) pending.push_back(index);
    while (!pending.empty()) {
        const ParsedTrack& key = tracks[pending[0]];
        std::vector<int> group;
        std::vector<int> rest;
        for (int index : pending) {
            const ParsedTrack& track = tracks[index];
            if (IAbs(track.red - key.red) <= 2 && IAbs(track.green - key.green) <= 2 && IAbs(track.blue - key.blue) <= 2) group.push_back(index);
            else rest.push_back(index);
        }
        pending.swap(rest);
        std::vector<ColorBlob> blobs = FindColorBlobs(image, search, key.red, key.green, key.blue);
        std::sort(blobs.begin(), blobs.end(), [](const ColorBlob& a, const ColorBlob& b) { return a.y0 < b.y0; });
        const int count = static_cast<int>(group.size()) < static_cast<int>(blobs.size())
                              ? static_cast<int>(group.size())
                              : static_cast<int>(blobs.size());
        SpotLog(L"swatches color=%d,%d,%d blobs=%d tracks=%d",
                key.red, key.green, key.blue, static_cast<int>(blobs.size()), static_cast<int>(group.size()));
        if (count <= 0) continue;
        std::vector<int> centers(static_cast<size_t>(count));
        for (int index = 0; index < count; ++index) centers[static_cast<size_t>(index)] = (blobs[static_cast<size_t>(index)].y0 + blobs[static_cast<size_t>(index)].y1) / 2;
        int pitch = 48;
        if (count >= 2) {
            std::vector<int> gaps;
            for (int index = 1; index < count; ++index) gaps.push_back(centers[static_cast<size_t>(index)] - centers[static_cast<size_t>(index - 1)]);
            std::sort(gaps.begin(), gaps.end());
            pitch = gaps[gaps.size() / 2];
            if (pitch < 16) pitch = 16;
        }
        const int half = pitch / 2;
        for (int index = 0; index < count; ++index) {
            const int center = centers[static_cast<size_t>(index)];
            int top = index == 0 ? center - half : (centers[static_cast<size_t>(index - 1)] + center) / 2;
            int bottom = index + 1 == count ? center + half : (center + centers[static_cast<size_t>(index + 1)]) / 2 - 1;
            if (top < layout.timeline.top) top = layout.timeline.top;
            if (bottom >= layout.timeline.bottom) bottom = layout.timeline.bottom - 1;
            if (bottom - top < 8) continue;
            TrackLane lane;
            lane.track = tracks[static_cast<size_t>(group[static_cast<size_t>(index)])];
            lane.top = top;
            lane.bottom = bottom;
            const ColorBlob& blob = blobs[static_cast<size_t>(index)];
            SpotLog(L"lane track=%s format=%s y=%d-%d swatch=%d-%d",
                    Utf8ToWide(lane.track.name).c_str(), Utf8ToWide(lane.track.format).c_str(),
                    lane.top, lane.bottom, blob.y0, blob.y1);
            lanes.push_back(std::move(lane));
        }
    }
    return !lanes.empty();
}


std::vector<unsigned char> EncodeBgraBmp(const unsigned char* bgra, int width, int height) {
    const int stride = width * 4;
    const uint32_t pixels = static_cast<uint32_t>(stride) * static_cast<uint32_t>(height);
    std::vector<unsigned char> file(54u + pixels, 0);
    auto put16 = [&](size_t at, uint16_t value) {
        file[at] = static_cast<unsigned char>(value);
        file[at + 1] = static_cast<unsigned char>(value >> 8);
    };
    auto put32 = [&](size_t at, uint32_t value) {
        file[at] = static_cast<unsigned char>(value);
        file[at + 1] = static_cast<unsigned char>(value >> 8);
        file[at + 2] = static_cast<unsigned char>(value >> 16);
        file[at + 3] = static_cast<unsigned char>(value >> 24);
    };
    file[0] = 'B';
    file[1] = 'M';
    put32(2, static_cast<uint32_t>(file.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<uint32_t>(width));
    put32(22, static_cast<uint32_t>(height));
    put16(26, 1);
    put16(28, 32);
    for (int y = 0; y < height; ++y) {
        const unsigned char* src = bgra + static_cast<size_t>(height - 1 - y) * static_cast<size_t>(stride);
        std::memcpy(file.data() + 54 + static_cast<size_t>(y) * static_cast<size_t>(stride), src, static_cast<size_t>(stride));
    }
    return file;
}

bool ParseRulerNumber(const std::string& text, double& value) {
    std::string digits;
    for (unsigned char ch : text) {
        if (ch >= '0' && ch <= '9') digits.push_back(static_cast<char>(ch));
        else if (ch == 'O' || ch == 'o') digits.push_back('0');
        else if (ch == ',' || ch == ' ') continue;
        else return false;
    }
    if (digits.empty()) return false;
    if (digits != "0" && digits.size() < 5) return false;
    value = std::strtod(digits.c_str(), nullptr);
    return true;
}

bool SampleAtScreenX(const CapturedWindow& image, const TimelineLayout& layout, int screenX, std::string& sampleOut) {
    sampleOut.clear();
    if (!layout.hasRuler) {
        SpotLog(L"ruler missing");
        return false;
    }
    int x0 = layout.ruler.left - image.screen.left;
    int y0 = layout.ruler.top - image.screen.top;
    int x1 = layout.ruler.right - image.screen.left;
    int y1 = layout.ruler.bottom - image.screen.top;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > image.width) x1 = image.width;
    if (y1 > image.height) y1 = image.height;
    const int width = x1 - x0;
    const int height = y1 - y0;
    if (width < 40 || height < 20) {
        SpotLog(L"ruler crop too small %d x %d", width, height);
        return false;
    }
    std::vector<unsigned char> crop(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    for (int y = 0; y < height; ++y) {
        const unsigned char* src = image.bgra.data() + (static_cast<size_t>(y0 + y) * static_cast<size_t>(image.width) + static_cast<size_t>(x0)) * 4u;
        std::memcpy(crop.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u, src, static_cast<size_t>(width) * 4u);
    }
    const std::vector<unsigned char> bmp = EncodeBgraBmp(crop.data(), width, height);
    struct Label { double sample; double x; };
    std::vector<Label> labels;
    std::wstring ocrError;
#if defined(HARKEN_HAS_WINRT_OCR)
    std::thread([&] {
        try {
            try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
            using winrt::Windows::Storage::Streams::InMemoryRandomAccessStream;
            using winrt::Windows::Storage::Streams::DataWriter;
            using winrt::Windows::Graphics::Imaging::BitmapDecoder;
            using winrt::Windows::Media::Ocr::OcrEngine;
            InMemoryRandomAccessStream stream;
            DataWriter writer(stream);
            writer.WriteBytes(winrt::array_view<uint8_t const>(bmp.data(), static_cast<uint32_t>(bmp.size())));
            writer.StoreAsync().get();
            stream.Seek(0);
            auto decoder = BitmapDecoder::CreateAsync(stream).get();
            auto bitmap = decoder.GetSoftwareBitmapAsync().get();
            auto engine = OcrEngine::TryCreateFromUserProfileLanguages();
            if (!engine) {
                ocrError = L"no ocr engine";
                return;
            }
            auto result = engine.RecognizeAsync(bitmap).get();
            auto linesView = result.Lines();
            for (uint32_t lineIndex = 0; lineIndex < linesView.Size(); ++lineIndex) {
                auto words = linesView.GetAt(lineIndex).Words();
                for (uint32_t wordIndex = 0; wordIndex < words.Size(); ++wordIndex) {
                    auto word = words.GetAt(wordIndex);
                    double sample = 0;
                    const std::string text = winrt::to_string(word.Text());
                    if (!ParseRulerNumber(text, sample)) continue;
                    const auto rect = word.BoundingRect();
                    Label label;
                    label.sample = sample;
                    label.x = static_cast<double>(layout.ruler.left) + static_cast<double>(rect.X + rect.Width * 0.5f);
                    labels.push_back(label);
                    if (labels.size() <= 8) {
                        SpotLog(L"ruler label %s x=%.0f", Utf8ToWide(text).c_str(), label.x);
                    }
                }
            }
        } catch (winrt::hresult_error const& ex) {
            ocrError = ex.message().c_str();
        } catch (...) {
            ocrError = L"ocr exception";
        }
    }).join();
#else
    ocrError = L"ocr not built";
#endif
    if (!ocrError.empty()) SpotLog(L"ruler ocr %s", ocrError.c_str());
    if (labels.size() < 2) {
        SpotLog(L"ruler labels=%d", static_cast<int>(labels.size()));
        return false;
    }
    const double count = static_cast<double>(labels.size());
    double sumX = 0, sumY = 0, sumXX = 0, sumXY = 0;
    for (const Label& label : labels) {
        sumX += label.x;
        sumY += label.sample;
        sumXX += label.x * label.x;
        sumXY += label.x * label.sample;
    }
    const double denom = count * sumXX - sumX * sumX;
    if (std::fabs(denom) < 1.0) return false;
    const double slope = (count * sumXY - sumX * sumY) / denom;
    const double intercept = (sumY - slope * sumX) / count;
    double sample = intercept + slope * static_cast<double>(screenX);
    if (sample < 0) sample = 0;
    const auto rounded = static_cast<unsigned long long>(sample + 0.5);
    sampleOut = std::to_string(rounded);
    SpotLog(L"ruler sample=%s slope=%.3f", Utf8ToWide(sampleOut).c_str(), slope);
    return true;
}

}  // namespace

DropDecision DecideDragRelease(const std::vector<std::string>& pathsUtf8) {
    const HWND root = ProToolsRootUnderCursor();
    if (!root) return DropDecision::NotProTools;
    POINT cursor{};
    if (!GetCursorPos(&cursor)) {
        SpotLog(L"reject no cursor");
        return DropDecision::Reject;
    }
    TimelineLayout layout;
    if (!FindTimelineLayout(root, layout) || !PointInRect(cursor, layout.timeline)) {
        SpotLog(L"reject outside timeline cursor=(%ld,%ld) hasTimeline=%d",
                cursor.x, cursor.y, layout.hasTimeline ? 1 : 0);
        return DropDecision::Reject;
    }
    bool sameChannels = false;
    const int channels = FileChannelCount(pathsUtf8, sameChannels);
    if (!sameChannels || channels <= 0) {
        SpotLog(L"reject unreadable or mixed channels=%d", channels);
        return DropDecision::Reject;
    }
    PtslClient client;
    if (!client.Connect()) {
        SpotLog(L"reject ptsl connect failed");
        return DropDecision::Reject;
    }
    std::string registered;
    std::string sessionId;
    if (!client.Call(70, "{\"company_name\":\"Harken Search\",\"application_name\":\"HarkenSearch\"}", "", registered, 4000) ||
        !ExtractJsonString(registered, "session_id", sessionId) || sessionId.empty()) {
        SpotLog(L"reject ptsl register failed");
        return DropDecision::Reject;
    }
    std::vector<ParsedTrack> tracks;
    if (!QueryAudioTracks(client, sessionId, tracks)) {
        SpotLog(L"reject track list failed");
        return DropDecision::Reject;
    }
    CapturedWindow image;
    if (!CaptureWindow(root, image)) {
        SpotLog(L"reject capture failed");
        return DropDecision::Reject;
    }
    std::vector<TrackLane> lanes;
    if (!BuildLanes(image, layout, tracks, lanes)) {
        SpotLog(L"reject no lane cursor=(%ld,%ld)", cursor.x, cursor.y);
        return DropDecision::Reject;
    }
    const TrackLane* hit = nullptr;
    int bestDistance = 0;
    for (const TrackLane& lane : lanes) {
        if (cursor.y < lane.top || cursor.y > lane.bottom) continue;
        const int center = (lane.top + lane.bottom) / 2;
        const int distance = IAbs(cursor.y - center);
        if (!hit || distance < bestDistance) {
            hit = &lane;
            bestDistance = distance;
        }
    }
    if (!hit) {
        SpotLog(L"reject not on a track lane cursor=(%ld,%ld) lanes=%d",
                cursor.x, cursor.y, static_cast<int>(lanes.size()));
        return DropDecision::Reject;
    }
    const int trackChannels = ChannelsForTrackFormat(hit->track.format);
    if (trackChannels != channels) {
        SpotLog(L"reject channel mismatch file=%d track=%d format=%s name=%s",
                channels, trackChannels,
                Utf8ToWide(hit->track.format).c_str(), Utf8ToWide(hit->track.name).c_str());
        return DropDecision::Reject;
    }
    SpotLog(L"native drop track=%s format=%s channels=%d cursor=(%ld,%ld)",
            Utf8ToWide(hit->track.name).c_str(), Utf8ToWide(hit->track.format).c_str(),
            channels, cursor.x, cursor.y);
    return DropDecision::Native;
}

bool SpotDraggedFiles(const std::vector<std::string>& pathsUtf8) {
    struct Item {
        std::wstring path;
        PcmWav wav;
        std::string clipName;
    };
    std::vector<Item> items;
    for (const std::string& path : pathsUtf8) {
        Item item;
        item.path = Utf8ToWide(NormalizePath(path));
        item.clipName = ClipNameFromPath(path);
        if (!ReadPcmWav(item.path, item.wav)) {
            SpotLog(L"file not pcm wav path=%s", item.path.c_str());
            continue;
        }
        items.push_back(std::move(item));
    }
    if (items.empty()) return false;

    PtslClient client;
    std::string sessionId;
    bool ptslReady = false;
    bool interleaved = false;
    std::vector<std::string> trackNames;
    if (client.Connect()) {
        std::string registered;
        if (client.Call(70, "{\"company_name\":\"Harken Search\",\"application_name\":\"HarkenSearch\"}", "", registered, 4000) &&
            ExtractJsonString(registered, "session_id", sessionId) && !sessionId.empty()) {
            SpotLog(L"ptsl session %s", Utf8ToWide(sessionId).c_str());
            if (!QueryInterleaved(client, sessionId, interleaved)) {
                interleaved = false;
                SpotLog(L"ptsl interleaved unknown, downmix stereo");
            } else {
                SpotLog(L"ptsl interleaved=%d", interleaved ? 1 : 0);
            }
            if (QuerySelectedAudioTracks(client, sessionId, trackNames) && !trackNames.empty()) {
                ptslReady = true;
            } else {
                SpotLog(L"ptsl no selected audio track");
            }
        } else {
            SpotLog(L"ptsl register failed %s", LogPreview(registered).c_str());
        }
    } else {
        SpotLog(L"ptsl connect failed");
    }

    bool any = false;
    for (const Item& item : items) {
        std::wstring spotPath = item.path;
        if (item.wav.channels > 1 && !interleaved) {
            std::wstring monoPath;
            if (DownmixToMonoFile(item.path, item.wav, monoPath)) spotPath = monoPath;
        }
        SpotLog(L"file ch=%d bits=%d rate=%d frames=%llu mono=%d path=%s",
                item.wav.channels, item.wav.bits, item.wav.rate,
                static_cast<unsigned long long>(item.wav.frames),
                spotPath == item.path ? 0 : 1, spotPath.c_str());
        bool placed = false;
        if (ptslReady) {
            std::string sample = "0";
            QuerySampleLocation(client, sessionId, sample);
            placed = PlaceOnSelectedTracks(client, sessionId, trackNames, spotPath, sample);
            SpotLog(L"ptsl place ok=%d sample=%s", placed ? 1 : 0, Utf8ToWide(sample).c_str());
        }
        if (placed) any = true;
        else if (SendClipListFallback(spotPath, item.wav.frames, item.clipName)) any = true;
    }
    SpotLog(L"spot done any=%d ptsl=%d", any ? 1 : 0, ptslReady ? 1 : 0);
    return any;
}


namespace {

constexpr int kMaxDragFiles = 32;
constexpr int kDragPathChars = 520;
constexpr LONG kPhaseDrag = 0;
constexpr LONG kPhaseNeedDecision = 1;
constexpr LONG kPhaseDrop = 2;
constexpr LONG kPhaseCancel = 3;

#pragma pack(push, 4)
struct DragIpc {
    volatile LONG phase;
    DWORD effect;
    LONG hr;
    LONG stage;
    LONG fileCount;
    volatile DWORD threadId;
    volatile LONG qc;
    volatile LONG dropArmed;
    wchar_t files[kMaxDragFiles][kDragPathChars];
};
#pragma pack(pop)
static_assert(sizeof(DragIpc) == 32 + 32 * 520 * sizeof(wchar_t), "DragIpc layout");

bool CreateMediumProcess(const std::wstring& exe, wchar_t* commandLine, PROCESS_INFORMATION& process) {
    HANDLE current = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY, &current)) return false;
    HANDLE linked = nullptr;
    TOKEN_LINKED_TOKEN info{};
    DWORD bytes = 0;
    if (GetTokenInformation(current, TokenLinkedToken, &info, sizeof(info), &bytes) && info.LinkedToken) linked = info.LinkedToken;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<wchar_t*>(L"winsta0\\default");
    BOOL created = FALSE;
    if (linked) {
        created = CreateProcessWithTokenW(linked, 0, exe.c_str(), commandLine, CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startup, &process);
        if (!created) {
            created = CreateProcessAsUserW(linked, exe.c_str(), commandLine, nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startup, &process);
        }
    }
    if (!created) {
        HANDLE duplicated = nullptr;
        if (DuplicateTokenEx(current, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &duplicated)) {
            PSID medium = nullptr;
            if (ConvertStringSidToSidW(L"S-1-16-8192", &medium)) {
                TOKEN_MANDATORY_LABEL label{};
                label.Label.Attributes = SE_GROUP_INTEGRITY;
                label.Label.Sid = medium;
                const DWORD labelSize = static_cast<DWORD>(sizeof(label) + GetLengthSid(medium));
                SetTokenInformation(duplicated, TokenIntegrityLevel, &label, labelSize);
                LocalFree(medium);
            }
            created = CreateProcessAsUserW(duplicated, exe.c_str(), commandLine, nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startup, &process);
            CloseHandle(duplicated);
        }
    }
    if (linked) CloseHandle(linked);
    CloseHandle(current);
    return created == TRUE;
}

}  // namespace


bool RunMediumIntegrityFileDrag(const std::vector<std::string>& pathsUtf8, void (*pump)(), HRESULT& dragResult, DWORD& effect) {
    dragResult = E_FAIL;
    effect = 0;
    if (pathsUtf8.empty() || pathsUtf8.size() > static_cast<size_t>(kMaxDragFiles)) return false;

    wchar_t modulePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, modulePath, MAX_PATH) == 0) return false;
    std::wstring helper(modulePath);
    const size_t slash = helper.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    helper.replace(slash + 1, std::wstring::npos, L"HarkenSearchDrag.exe");
    if (GetFileAttributesW(helper.c_str()) == INVALID_FILE_ATTRIBUTES) {
        SpotLog(L"medium drag helper missing %s", helper.c_str());
        return false;
    }

    const std::wstring mapName = L"Local\\HarkenSearchDrag." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount());
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;WD)(A;;GA;;;SY)S:(ML;;NW;;;LW)",
            SDDL_REVISION_1, &descriptor, nullptr)) {
        SpotLog(L"medium drag security failed gle=%lu", GetLastError());
        return false;
    }
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = descriptor;
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(DragIpc), mapName.c_str());
    LocalFree(descriptor);
    if (!mapping) {
        SpotLog(L"medium drag map failed gle=%lu", GetLastError());
        return false;
    }
    auto* ipc = static_cast<DragIpc*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DragIpc)));
    if (!ipc) {
        CloseHandle(mapping);
        return false;
    }
    std::memset(ipc, 0, sizeof(*ipc));
    ipc->dropArmed = 1;
    for (size_t index = 0; index < pathsUtf8.size(); ++index) {
        const std::wstring wide = Utf8ToWide(NormalizePath(pathsUtf8[index]));
        if (wide.empty() || wide.size() >= static_cast<size_t>(kDragPathChars)) {
            UnmapViewOfFile(ipc);
            CloseHandle(mapping);
            return false;
        }
        wcscpy_s(ipc->files[index], kDragPathChars, wide.c_str());
        ipc->fileCount = static_cast<LONG>(index + 1);
    }

    std::wstring command = L"\"" + helper + L"\" " + mapName;
    std::vector<wchar_t> commandBuffer(command.begin(), command.end());
    commandBuffer.push_back(L'\0');
    PROCESS_INFORMATION process{};
    if (!CreateMediumProcess(helper, commandBuffer.data(), process)) {
        SpotLog(L"medium drag launch failed gle=%lu helper=%s", GetLastError(), helper.c_str());
        UnmapViewOfFile(ipc);
        CloseHandle(mapping);
        return false;
    }
    SpotLog(L"medium drag pid=%lu files=%ld", process.dwProcessId, ipc->fileCount);
    AllowSetForegroundWindow(ASFW_ANY);

    bool decided = false;
    bool sawButtonDown = false;
    DWORD decidedAt = 0;
    const DWORD dragStarted = GetTickCount();
    for (;;) {
        const DWORD wait = WaitForSingleObject(process.hProcess, 15);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(message.wParam));
                InterlockedExchange(&ipc->phase, kPhaseCancel);
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (pump) pump();
        ReleaseCapture();
        const bool buttonDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        ipc->dropArmed = buttonDown ? 1 : 0;
        if (ipc->threadId != 0) {
            POINT cursor{};
            GetCursorPos(&cursor);
            PostThreadMessageW(ipc->threadId, WM_MOUSEMOVE, buttonDown ? MK_LBUTTON : 0,
                MAKELPARAM(static_cast<WORD>(static_cast<SHORT>(cursor.x)),
                           static_cast<WORD>(static_cast<SHORT>(cursor.y))));
        }
        if (buttonDown) sawButtonDown = true;
        const bool escape = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (!decided && escape) {
            decided = true;
            decidedAt = GetTickCount();
            InterlockedExchange(&ipc->phase, kPhaseCancel);
            SpotLog(L"medium decision=escape");
        } else if (!decided && sawButtonDown && !buttonDown) {
            decided = true;
            decidedAt = GetTickCount();
            ::HarkenSearch::AudioDragCard::HideForDrop();
            InterlockedExchange(&ipc->phase, kPhaseDrop);
            SpotLog(L"medium file drop");
        }
        if (decided && wait != WAIT_OBJECT_0 && decidedAt != 0) {
            const DWORD limit = ipc->phase == kPhaseCancel ? 800 : (ipc->qc > 0 ? 15000 : 2500);
            if (GetTickCount() - decidedAt > limit) {
            SpotLog(L"medium drag helper stuck stage=%ld phase=%ld qc=%ld", ipc->stage, ipc->phase, ipc->qc);
            TerminateProcess(process.hProcess, 1);
            break;
            }
        }
        if (wait == WAIT_OBJECT_0) break;
    }

        dragResult = static_cast<HRESULT>(ipc->hr);
    effect = ipc->effect;
    SpotLog(L"medium drag done stage=%ld phase=%ld hr=0x%08X effect=%lu",
            ipc->stage, ipc->phase, static_cast<unsigned>(ipc->hr), ipc->effect);
    UnmapViewOfFile(ipc);
    CloseHandle(mapping);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

}  // namespace HarkenSearch::ProToolsExternalSpot
