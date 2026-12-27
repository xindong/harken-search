#include "ReaperEditRunner.h"

#if defined(_WIN32) || defined(__APPLE__) // parity: shared
#include "ReaperExportScript.h"
#include "platform/filesystem.h"
#include "platform/process_launch.h"
#ifdef __APPLE__
#include "platform/reaper_project_macos.h"
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#endif

#include <stdexcept>

namespace harken::reaper_project {

#if defined(_WIN32) || defined(__APPLE__) // parity: shared
namespace {

namespace fs = std::filesystem;
namespace pal = Platform::FileSystem;

void WriteBytes(const fs::path& path, std::string_view bytes) {
    pal::StreamWriter file;
    if (!file.Open(path.u8string(), false, true) || !file.Write(bytes) || !file.CloseChecked())
        throw std::runtime_error("Cannot write REAPER render request");
}

std::uintmax_t ByteSize(const fs::path& path) {
    std::error_code error;
    const auto size = pal::FileByteSize(path, error);
    if (error) throw std::runtime_error("Cannot read the REAPER project size");
    return size;
}

std::int64_t WriteStamp(const fs::path& path) {
    std::error_code error;
    std::int64_t nanos = 0;
    if (!pal::LastWriteNanoseconds(path, nanos, error))
        throw std::runtime_error("Cannot read the REAPER project time");
    return nanos;
}

bool RegularFile(const fs::path& path) {
    std::error_code error;
    return pal::IsRegularFile(path, error);
}

fs::path Canonical(const fs::path& path) {
    const auto resolved = pal::CanonicalPath(path.u8string());
    if (resolved.empty()) throw std::runtime_error("Cannot resolve the REAPER project path");
    return fs::u8path(resolved);
}

// A missing or empty receipt means REAPER had nothing to report.
std::string ReadReceipt(const fs::path& path) {
    constexpr std::uint64_t limit = 8191;
    std::error_code error;
    const auto size = pal::FileByteSize(path, error);
    if (error || size == 0) return {};
    auto bytes = pal::ReadBinaryFileIfSizeAtMost(path, limit);
    if (!bytes) throw std::runtime_error("Invalid REAPER render response");
    return std::move(*bytes);
}

std::string LuaText(std::string_view value) {
    std::string quoted{"\""};
    for (const unsigned char byte : value) {
        quoted.push_back('\\');
        quoted.push_back(static_cast<char>('0' + byte / 100));
        quoted.push_back(static_cast<char>('0' + byte / 10 % 10));
        quoted.push_back(static_cast<char>('0' + byte % 10));
    }
    quoted.push_back('"');
    return quoted;
}

void WriteNumber(std::ostream& stream, std::string_view field, double value) {
    if (!std::isfinite(value))
        throw std::runtime_error("Invalid REAPER edit value");
    stream << ',' << field << '=' << value;
}

fs::path ReserveRevision(const fs::path& root) {
    static std::atomic<uint64_t> sequence{0};
    std::error_code error;
    pal::CreateDirectoryTree(root, error);
    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto now = std::chrono::system_clock::now().time_since_epoch().count();
        const auto name = std::to_string(now) + "-" + std::to_string(sequence.fetch_add(1));
        const auto dir = root / name;
        if (pal::CreateSingleDirectory(dir, error)) return dir;
    }
    throw std::runtime_error("Cannot reserve a REAPER revision directory");
}

std::string BuildScript(const EditRequest& request, const Preview& preview, const fs::path& job) {
    std::ostringstream script;
    script.imbue(std::locale::classic());
    script << std::setprecision(std::numeric_limits<double>::max_digits10);
    const auto source = LuaText(request.project.generic_u8string());
    script << "local ok, value, reason = pcall(function()\n"
           << "reaper.Main_openProject(\"noprompt:\" .. " << source << ")\n"
           << "return assert(loadfile(" << LuaText((job / "export.lua").generic_u8string())
           << "))(\"edit\", {source=" << source << ",root=" << LuaText(job.generic_u8string());
    WriteNumber(script, "rangeStart", preview.renderStart);
    WriteNumber(script, "rangeEnd", preview.renderEnd);
    script << ",edits={";
    for (const auto& edit : request.edits) {
        script << "{id=" << LuaText(edit.id);
        if (edit.start) WriteNumber(script, "start", *edit.start);
        if (edit.length) WriteNumber(script, "length", *edit.length);
        if (edit.gainScale) WriteNumber(script, "gainScale", *edit.gainScale);
        script << "},";
    }
    script << '}';
    if (request.auditionTracks) {
        script << ",audition={";
        for (const auto& id : *request.auditionTracks)
            script << LuaText(id) << ',';
        script << '}';
    }
    script << "})\nend)\n"
           << "local file = assert(io.open((ok and value) and "
           << LuaText((job / "complete").generic_u8string()) << " or "
           << LuaText((job / "failed").generic_u8string()) << ", \"wb\"))\n"
           << "file:write((ok and value) or tostring(reason or value))\n"
           << "file:close()\n"
           << "reaper.Main_OnCommand(40004, 0)\n";
    return script.str();
}

#ifdef __APPLE__
using Platform::ReaperMac::RunRender;
#else
std::wstring QuoteFile(const fs::path& file) {
    return L"\"" + file.wstring() + L"\"";
}

Platform::ProcessRunResult RunRender(const fs::path& executable, const fs::path& job) {
    const auto command = QuoteFile(executable) + L" -newinst -nosplash -noactivate -ignoreerrors -cfgfile " +
                         QuoteFile(job / "reaper.ini") + L" -splashlog " + QuoteFile(job / "startup.log") +
                         L" -new " + QuoteFile(job / "render.lua");
    return Platform::RunProcessAndWait(executable.native(), command, {true, false, true}, 120000, 124);
}
#endif

void WriteRenderProfile(const fs::path& job, const fs::path& resources) {
    const auto emptyPlugins = job / "empty-plugins";
    std::error_code created;
    pal::CreateSingleDirectory(emptyPlugins, created);
    if (created) throw std::runtime_error("Cannot prepare the REAPER render profile");
    const auto fallback = emptyPlugins.u8string();
    std::map<std::string, std::string> allowed{
        {"vstpath", fallback}, {"vstpath64", fallback}, {"clappath", fallback}};
    std::istringstream source(pal::ReadBinaryFileIfSizeAtMost(resources / "reaper.ini", 16 * 1024 * 1024)
                                  .value_or(std::string()));
    bool reaperSection = false;
    for (std::string line; std::getline(source, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line.front() == '[') reaperSection = line == "[REAPER]";
        if (!reaperSection) continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        const auto entry = allowed.find(line.substr(0, equals));
        if (entry != allowed.end() && equals + 1 < line.size() &&
            line.size() < 32768 && line.find('\0') == std::string::npos)
            entry->second = line.substr(equals + 1);
    }
#ifdef __APPLE__
    const char* caches[] = {"reaper-vstplugins_arm64.ini", "reaper-clap-macos-arm64.ini", "reaper-auplugins64.ini"};
#else
    const char* caches[] = {"reaper-vstplugins64.ini", "reaper-vstshells64.ini", "reaper-clap-win64.ini"};
#endif
    for (const auto* name : caches) {
        const auto original = resources / name;
        std::error_code error;
        if (pal::FileByteSize(original, error) <= 2 * 1024 * 1024 && !error)
            pal::CopyFile(original.u8string(), (job / name).u8string(), false);
    }
    std::string ini = "[REAPER]\nrunafterstartup=\n";
    for (const auto& [key, value] : allowed) ini += key + "=" + value + "\n";
#ifdef __APPLE__
    ini += "coreaudiobs=512\ncoreaudiobsuse=0\ncoreaudiosrate=48000\ncoreaudiosrateuse=0\ncoreaudioignorereset=0\n"
           "coreaudioindevnew=<default>\ncoreaudiooutdevnew=<default>\ncoreaudioignprojsr=1\nrenderclosewhendone=4\n";
#else
    ini += "[audioconfig]\nmode=4\n";
#endif
    WriteBytes(job / "reaper.ini", ini);
}

}
#endif

EditResult RenderEditedProject(const std::filesystem::path& configured,
                               const std::filesystem::path& revisionRoot,
                               const EditRequest& request, const std::filesystem::path& reaperResource) {
#if defined(_WIN32) || defined(__APPLE__)
#ifdef __APPLE__
    const auto executable = Platform::ReaperMac::ResolveExecutable(configured);
    if (!RegularFile(executable))
#else
    const auto& executable = configured;
    if (!RegularFile(executable) ||
        !EqualsAscii(std::basic_string_view<wchar_t>(executable.extension().native()), ".exe"))
#endif
        throw std::runtime_error("REAPER executable is not configured");
    if ((request.edits.empty() && !request.auditionTracks) || request.edits.size() > 20000 ||
        (request.auditionTracks && request.auditionTracks->size() > 512))
        throw std::runtime_error("Invalid REAPER render request");
    const auto project = Canonical(request.project);
    const auto stamp = WriteStamp(project);
    const auto size = ByteSize(project);
    const auto preview = ReadPreview(project);
    auto inputs = request;
    inputs.project = project;
    const auto job = ReserveRevision(fs::u8path(pal::AbsolutePath(revisionRoot.u8string())));
    WriteBytes(job / "export.lua", {reinterpret_cast<const char*>(ReaperExportScript), sizeof(ReaperExportScript)});
    WriteBytes(job / "render.lua", BuildScript(inputs, preview, job));
#ifdef __APPLE__
    WriteRenderProfile(job, reaperResource.empty() ? Platform::ReaperMac::ResourceDirectory() : reaperResource);
#else
    WriteRenderProfile(job, reaperResource.empty() ? executable.parent_path() : reaperResource);
#endif
    const auto process = RunRender(executable, job);
    if (process.status == Platform::ProcessRunStatus::TimedOut)
        throw std::runtime_error("Timed out waiting for REAPER to render the updated project");
    if (process.status != Platform::ProcessRunStatus::Completed || process.exitCode != 0)
        throw std::runtime_error("REAPER could not render the updated project (exit " +
            std::to_string(process.exitCode) + ", system error " + std::to_string(process.systemError) + ")");
    const auto failure = ReadReceipt(job / "failed");
    if (!failure.empty())
        throw std::runtime_error(failure);
    const auto response = ReadReceipt(job / "complete");
    if (response.empty())
        throw std::runtime_error("REAPER did not return a rendered project");
    const auto result = NativeTransferPath(std::filesystem::u8path(response));
    if (result.empty() || result.parent_path().parent_path() != Canonical(job) ||
        stamp != WriteStamp(project) || size != ByteSize(project))
        throw std::runtime_error("The REAPER project changed during rendering");
    const auto revised = ReadPreview(result);
    if (revised.frames != preview.frames || revised.sampleRate != preview.sampleRate)
        throw std::runtime_error("The edited REAPER project returned a different playback range");
    const auto audition = request.auditionTracks ? revised.mix.parent_path() / "audition.wav" : revised.mix;
    if (!RegularFile(audition))
        throw std::runtime_error("The updated REAPER audition file is missing");
    return {result, audition};
#else
    static_cast<void>(configured);
    static_cast<void>(revisionRoot);
    static_cast<void>(request);
    static_cast<void>(reaperResource);
    throw std::runtime_error("REAPER edit rendering is not available on this platform");
#endif
}

}
