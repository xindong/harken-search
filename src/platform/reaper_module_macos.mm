#include "reaper_module_macos.h"
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <cstring>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <string_view>

namespace Platform {
namespace {
bool IsReaperBundle(std::string_view bytes, const std::string& version, const std::string& manifest) {
    mach_header_64 header{};
    if (bytes.size() < sizeof(header)) return false;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic != MH_MAGIC_64 || header.filetype != MH_BUNDLE ||
        header.sizeofcmds > bytes.size() - sizeof(header)) return false;
    return bytes.find("_ReaperPluginEntry") != bytes.npos &&
           bytes.find(version) != bytes.npos && bytes.find(manifest) != bytes.npos;
}
}

// Inspect the shipped module without running code from UserPlugins. The doctor
// independently checks architecture and compares each staged copy byte-for-byte.
bool MatchesReaperModule(const std::string& path, const std::string& version, const std::string& manifest) {
    @autoreleasepool {
        NSData* image = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path.c_str()]
                                               options:NSDataReadingMappedIfSafe error:nil];
        if (!image.length) return false;
        const std::string_view bytes(static_cast<const char*>(image.bytes), image.length);
        fat_header fat{};
        if (bytes.size() < sizeof(fat)) return false;
        std::memcpy(&fat, bytes.data(), sizeof(fat));
        if (ntohl(fat.magic) != FAT_MAGIC) return IsReaperBundle(bytes, version, manifest);
        // A universal plug-in must contain the same extension in every slice.
        const size_t count = ntohl(fat.nfat_arch);
        if (!count || count > (bytes.size() - sizeof(fat)) / sizeof(fat_arch)) return false;
        for (size_t i = 0; i < count; ++i) {
            fat_arch slice{};
            std::memcpy(&slice, bytes.data() + sizeof(fat) + i * sizeof(slice), sizeof(slice));
            const size_t start = ntohl(slice.offset), size = ntohl(slice.size);
            if (start > bytes.size() || size > bytes.size() - start ||
                !IsReaperBundle(bytes.substr(start, size), version, manifest)) return false;
        }
        return true;
    }
}
} // namespace Platform
