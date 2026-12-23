#include "ReaperEditRunner.h"

#ifdef _WIN32
#include "ReaperExportScript.h"
#include "platform/process_launch.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#endif

#include <stdexcept>

namespace harken::reaper_project {

#ifdef _WIN32
namespace {

namespace fs = std::filesystem;

void WriteFile(const fs::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary);
    if (!file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Cannot write REAPER render request");
    file.close();
    if (!file)
        throw std::runtime_error("Cannot close REAPER render request");
}

std::string ReadReceipt(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::string result(8192, '\0');
    file.read(result.data(), static_cast<std::streamsize>(result.size()));
    const auto size = file.gcount();
    if (size == static_cast<std::streamsize>(result.size()) || file.bad())
        throw std::runtime_error("Invalid REAPER render response");
    result.resize(static_cast<std::size_t>(size));
    return result;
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
    fs::create_directories(root);
    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto now = std::chrono::system_clock::now().time_since_epoch().count();
        const auto name = std::to_string(now) + "-" + std::to_string(sequence.fetch_add(1));
        const auto dir = root / name;
        if (fs::create_directory(dir)) return dir;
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

std::wstring QuoteFile(const fs::path& file) {
    return L"\"" + file.wstring() + L"\"";
}

void WriteRenderProfile(const fs::path& job, const fs::path& resources) {
    const auto emptyPlugins = job / "empty-plugins";
    fs::create_directory(emptyPlugins);
    const auto fallback = emptyPlugins.u8string();
    std::map<std::string, std::string> allowed{
        {"vstpath", fallback}, {"vstpath64", fallback}, {"clappath", fallback}};
    std::ifstream source(resources / "reaper.ini", std::ios::binary);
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
    for (const auto* name : {"reaper-vstplugins64.ini", "reaper-vstshells64.ini", "reaper-clap-win64.ini"}) {
        const auto original = resources / name;
        std::error_code error;
        if (fs::file_size(original, error) <= 2 * 1024 * 1024 && !error)
            fs::copy_file(original, job / name, fs::copy_options::none, error);
    }
    std::string ini = "[REAPER]\nrunafterstartup=\n";
    for (const auto& [key, value] : allowed) ini += key + "=" + value + "\n";
    ini += "[audioconfig]\nmode=4\n";
    WriteFile(job / "reaper.ini", ini);
}

}
#endif

EditResult RenderEditedProject(const std::filesystem::path& executable,
                               const std::filesystem::path& revisionRoot,
                               const EditRequest& request, const std::filesystem::path& reaperResource) {
#ifdef _WIN32
    if (!std::filesystem::is_regular_file(executable) ||
        !EqualsAscii(std::basic_string_view<wchar_t>(executable.extension().native()), ".exe"))
        throw std::runtime_error("REAPER executable is not configured");
    if ((request.edits.empty() && !request.auditionTracks) || request.edits.size() > 20000 ||
        (request.auditionTracks && request.auditionTracks->size() > 512))
        throw std::runtime_error("Invalid REAPER render request");
    const auto project = std::filesystem::canonical(request.project);
    const auto stamp = std::filesystem::last_write_time(project);
    const auto size = std::filesystem::file_size(project);
    const auto preview = ReadPreview(project);
    auto inputs = request;
    inputs.project = project;
    const auto job = ReserveRevision(std::filesystem::absolute(revisionRoot));
    WriteFile(job / "export.lua", {reinterpret_cast<const char*>(ReaperExportScript), sizeof(ReaperExportScript)});
    WriteFile(job / "render.lua", BuildScript(inputs, preview, job));
    WriteRenderProfile(job, reaperResource.empty() ? executable.parent_path() : reaperResource);
    const auto command = QuoteFile(executable) + L" -newinst -nosplash -noactivate -ignoreerrors -cfgfile " +
                         QuoteFile(job / "reaper.ini") + L" -splashlog " + QuoteFile(job / "startup.log") +
                         L" -new " + QuoteFile(job / "render.lua");
    const auto process = Platform::RunProcessAndWait(executable.native(), command, {true, false, true}, 120000, 124);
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
    if (result.empty() || result.parent_path().parent_path() != std::filesystem::canonical(job) ||
        stamp != std::filesystem::last_write_time(project) || size != std::filesystem::file_size(project))
        throw std::runtime_error("The REAPER project changed during rendering");
    const auto revised = ReadPreview(result);
    if (revised.frames != preview.frames || revised.sampleRate != preview.sampleRate)
        throw std::runtime_error("The edited REAPER project returned a different playback range");
    const auto audition = request.auditionTracks ? revised.mix.parent_path() / "audition.wav" : revised.mix;
    if (!std::filesystem::is_regular_file(audition))
        throw std::runtime_error("The updated REAPER audition file is missing");
    return {result, audition};
#else
    static_cast<void>(executable);
    static_cast<void>(revisionRoot);
    static_cast<void>(request);
    static_cast<void>(reaperResource);
    throw std::runtime_error("REAPER edit rendering is not available on this platform");
#endif
}

}
