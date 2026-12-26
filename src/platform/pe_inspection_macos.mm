#ifdef __APPLE__

#include "pe_inspection.h"
#import <Foundation/Foundation.h>
#include <mach/machine.h>

namespace Platform::PeInspection {

StringResult ReadArchitecture(const std::string& pathUtf8) {
    @autoreleasepool {
        NSString* path = [NSString stringWithUTF8String:pathUtf8.c_str()];
        if (!path.length) return {Status::InvalidArgument, {}, 0};
        CFArrayRef architectures = CFBundleCopyExecutableArchitecturesForURL(
            (CFURLRef)[NSURL fileURLWithPath:path]);
        if (!architectures) return {Status::InvalidFormat, {}, 0};
        NSArray* values = (NSArray*)architectures;
        const bool arm = [values containsObject:@(CPU_TYPE_ARM64)];
        const bool intel = [values containsObject:@(CPU_TYPE_X86_64)];
        CFRelease(architectures);
#ifdef __arm64__
        if (arm) return {Status::Success, "arm64", 0};
#endif
        if (intel) return {Status::Success, "x64", 0};
        if (arm) return {Status::Success, "arm64", 0};
        return {Status::ValueUnavailable, {}, 0};
    }
}

StringResult ReadFileVersion(const std::string& /*pathUtf8*/) {
    StringResult result;
    result.status = Status::Unsupported;
    return result;
}

StringResult ReadVersionString(const std::string& /*pathUtf8*/,
                               const std::string& /*keyUtf8*/) {
    StringResult result;
    result.status = Status::Unsupported;
    return result;
}

ExportResult ProbeExport(const std::string& /*pathUtf8*/,
                         const std::string& /*exportName*/) {
    ExportResult result;
    result.status = Status::Unsupported;
    return result;
}

} // namespace Platform::PeInspection

#endif // __APPLE__
