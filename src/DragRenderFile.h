#pragma once

#include <atomic>
#include <filesystem>
#include <string>

#ifdef __APPLE__
inline constexpr bool kStageNamedDragRender = true;
#else
inline constexpr bool kStageNamedDragRender = false;
#endif

// Only a rendered WAV is staged. Never write metadata through a link to a
// library original. The public name appears after rendering and metadata finish.
class DragRenderFile {
public:
    DragRenderFile(const std::string& destination, bool staging) : destination_(destination) {
        if (!staging) { path_ = destination; return; }
        namespace fs = std::filesystem;
        const auto parent = fs::u8path(destination).parent_path();
        static std::atomic<unsigned long> serial{0};
        for (int i = 0; i < 64; ++i) {
            auto dir = parent / (".harken-render-" + std::to_string(++serial));
            std::error_code ec;
            if (fs::create_directory(dir, ec)) {
                directory_ = dir;
                path_ = (dir / "render.wav").u8string();
                return;
            }
            if (ec && ec != std::errc::file_exists) return;
        }
    }
    DragRenderFile(const DragRenderFile&) = delete;
    DragRenderFile& operator=(const DragRenderFile&) = delete;
    ~DragRenderFile() {
        if (directory_.empty()) return;
        std::error_code ec;
        std::filesystem::remove(directory_ / "render.wav", ec);
        std::filesystem::remove(directory_, ec);
    }
    const std::string& path() const { return path_; }
    bool publish() const {
        if (path_.empty()) return false;
        if (directory_.empty()) return true;
        namespace fs = std::filesystem;
        const auto src = fs::u8path(path_), dst = fs::u8path(destination_);
        std::error_code ec;
        fs::create_hard_link(src, dst, ec);
        if (!ec) return true;
        // Filesystems without links may still support an exclusive copy.
        return ec != std::errc::file_exists && fs::copy_file(src, dst, fs::copy_options::none, ec);
    }
private:
    std::string destination_, path_;
    std::filesystem::path directory_;
};
