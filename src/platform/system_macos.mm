#ifdef __APPLE__

#include "system.h"
#include "text_encoding.h"

#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <IOKit/storage/IOStorageDeviceCharacteristics.h>

#include <dispatch/dispatch.h>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <memory>
#include <sys/mount.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdlib>
#include <mach/mach.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>

namespace Platform {

std::wstring LegacyHardwareFingerprint() { return L"NON_WINDOWS_PLATFORM"; }
bool ProtectUserData(std::string_view, std::string& protectedBytes) {
    protectedBytes.clear();
    return false;
}
bool UnprotectUserData(std::string_view, std::string& plaintext) {
    plaintext.clear();
    return false;
}
bool StoreGenericCredential(const std::string&, std::string_view) { return false; }
bool LoadGenericCredential(const std::string&, std::string& value) {
    value.clear();
    return false;
}
bool DeleteGenericCredential(const std::string&) { return true; }

bool IsSystemDarkMode() {
    NSString* appearance = [[NSUserDefaults standardUserDefaults]
        stringForKey:@"AppleInterfaceStyle"];
    return [appearance isEqualToString:@"Dark"];
}

namespace {

struct DiskReadTarget {
    std::string path;
    off_t offset = 0;
};

bool IsExternalDiskVolume(NSURL* url) {
    NSNumber* local = nil;
    NSNumber* internal = nil;
    if (![url getResourceValue:&local forKey:NSURLVolumeIsLocalKey error:nil]
        || !local.boolValue
        || ![url getResourceValue:&internal forKey:NSURLVolumeIsInternalKey error:nil]
        || !internal || internal.boolValue) return false;

    struct statfs volume {};
    if (statfs(url.fileSystemRepresentation, &volume) != 0
        || strncmp(volume.f_mntfromname, "/dev/disk", 9) != 0) return false;
    const io_service_t media = IOServiceGetMatchingService(kIOMainPortDefault,
        IOBSDNameMatching(kIOMainPortDefault, 0, volume.f_mntfromname + 5));
    if (!media) return false;
    CFDictionaryRef characteristics = static_cast<CFDictionaryRef>(IORegistryEntrySearchCFProperty(
        media, kIOServicePlane, CFSTR(kIOPropertyDeviceCharacteristicsKey),
        kCFAllocatorDefault, kIORegistryIterateRecursively | kIORegistryIterateParents));
    IOObjectRelease(media);
    if (!characteristics) return false;
    const auto medium = CFDictionaryGetValue(characteristics, CFSTR(kIOPropertyMediumTypeKey));
    // USB bridges can omit the medium type even when the drive is mechanical.
    const bool couldBeRotational = !medium || CFEqual(medium, CFSTR(kIOPropertyMediumTypeRotationalKey));
    CFRelease(characteristics);
    return couldBeRotational;
}

bool ReadDiskBlock(DiskReadTarget& target, dev_t device) {
    const int fd = open(target.path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd == -1) return false;

    struct stat info {};
    char block[4096];
    bool readBlock = false;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_dev == device
        && info.st_size > 0 && fcntl(fd, F_NOCACHE, 1) == 0) {
        if (target.offset >= info.st_size) target.offset = 0;
        const ssize_t count = pread(fd, block, sizeof(block), target.offset);
        if (count > 0) {
            target.offset += count;
            readBlock = true;
        }
    }
    close(fd);
    return readBlock;
}

void TickleExternalDisks(std::map<std::string, DiskReadTarget>& targets,
                         dispatch_source_t timer) {
    NSFileManager* files = [NSFileManager defaultManager];
    std::map<std::string, DiskReadTarget> previousTargets;
    previousTargets.swap(targets);
    for (NSURL* volume in [files mountedVolumeURLsIncludingResourceValuesForKeys:nil
                options:NSVolumeEnumerationSkipHiddenVolumes]) {
        if (dispatch_source_testcancel(timer)) return;
        if (!IsExternalDiskVolume(volume)) continue;

        const char* mount = volume.fileSystemRepresentation;
        struct stat root {};
        if (stat(mount, &root) != 0) continue;

        auto previous = previousTargets.find(mount);
        if (previous != previousTargets.end() && ReadDiskBlock(previous->second, root.st_dev)) {
            targets.emplace(mount, std::move(previous->second));
            continue;
        }

        NSDirectoryEnumerator* entries = [files enumeratorAtURL:volume
            includingPropertiesForKeys:@[NSURLIsRegularFileKey]
            options:NSDirectoryEnumerationSkipsHiddenFiles | NSDirectoryEnumerationSkipsPackageDescendants
            errorHandler:nil];
        for (NSURL* entry in entries) {
            if (dispatch_source_testcancel(timer)) return;
            NSNumber* regular = nil;
            if (![entry getResourceValue:&regular forKey:NSURLIsRegularFileKey error:nil]
                || !regular.boolValue) continue;
            DiskReadTarget target{entry.fileSystemRepresentation};
            if (ReadDiskBlock(target, root.st_dev)) {
                targets.emplace(mount, std::move(target));
                break;
            }
        }
    }
}

} // namespace

void SetDiskIdlePrevention(bool enabled) {
    static IOPMAssertionID assertion = kIOPMNullAssertionID;
    static dispatch_source_t timer = nullptr;
    if (enabled && !timer) {
        // Some external enclosures enter standby independently of macOS power policy.
        auto queue = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
        auto source = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
        auto targets = std::make_shared<std::map<std::string, DiskReadTarget>>();
        dispatch_source_set_timer(source, DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC, NSEC_PER_SEC);
        dispatch_source_set_event_handler(source, ^{
            @autoreleasepool {
                if (!dispatch_source_testcancel(source)) TickleExternalDisks(*targets, source);
            }
        });
        dispatch_activate(source);
        timer = source;
    } else if (!enabled && timer) {
        dispatch_source_cancel(timer);
#if !__has_feature(objc_arc)
        dispatch_release(timer);
#endif
        timer = nullptr;
    }

    if (enabled == (assertion != kIOPMNullAssertionID)) return;
    if (enabled) {
        IOPMAssertionID newAssertion = kIOPMNullAssertionID;
        IOReturn result = IOPMAssertionCreateWithName(
            kIOPMAssertPreventDiskIdle, kIOPMAssertionLevelOn,
            CFSTR("Harken Search: Keep disks awake while open"), &newAssertion);
        if (result == kIOReturnSuccess) {
            assertion = newAssertion;
        } else {
            NSLog(@"Unable to prevent disk idle (IOKit error 0x%08x)", static_cast<unsigned int>(result));
        }
    } else {
        IOReturn result = IOPMAssertionRelease(assertion);
        if (result == kIOReturnSuccess) {
            assertion = kIOPMNullAssertionID;
        } else {
            NSLog(@"Unable to release disk idle assertion (IOKit error 0x%08x)", static_cast<unsigned int>(result));
        }
    }
}

void WriteDebuggerOutput(std::string_view) {}

bool CloseInternetHandle(void* handle) {
    (void)handle;
    return false;
}

ProcessArgumentResult ReadProcessArgument(uint32_t /*index*/) {
    return {};
}

void FreeComTaskMemory(void* handle) {
    (void)handle;
}

void* OpenInternetSession(const wchar_t* /*agent*/, uint32_t /*accessType*/) {
    return nullptr;
}

bool SetInternetOption(void* /*handle*/, uint32_t /*option*/, uint32_t /*value*/) {
    return false;
}

void* ConnectInternetHttp(void* /*session*/, const std::wstring& /*host*/, uint16_t /*port*/) {
    return nullptr;
}

void* OpenHttpRequest(void* /*connection*/,
                      const wchar_t* /*method*/,
                      const std::wstring& /*path*/,
                      uint32_t /*flags*/,
                      const wchar_t* /*acceptType*/) {
    return nullptr;
}

bool SendHttpRequest(void* /*request*/,
                     const std::wstring& /*headers*/,
                     const void* /*body*/,
                     uint32_t /*bodyBytes*/) {
    return false;
}

bool QueryHttpInfoNumber(void* /*request*/, uint32_t /*infoLevel*/, uint32_t& value) {
    value = 0;
    return false;
}

void* OpenPreconfiguredInternetSession(const wchar_t* /*agent*/) {
    return nullptr;
}

bool SetInternetTimeouts(void* /*handle*/, uint32_t /*timeoutMs*/) {
    return false;
}

void* ConnectInternetHttps(void* /*session*/, const std::wstring& /*host*/) {
    return nullptr;
}

void* OpenSecureJsonPostRequest(void* /*connection*/, const std::wstring& /*path*/) {
    return nullptr;
}

void* OpenJsonPostRequest(void* /*connection*/, const std::wstring& /*path*/, bool /*secure*/) {
    return nullptr;
}

bool QueryHttpStatusCode(void* /*request*/, uint32_t& statusCode) {
    statusCode = 0;
    return false;
}

void* OpenInternetUrl(void* /*session*/, const std::wstring& /*url*/, uint32_t /*flags*/) {
    return nullptr;
}

bool ReadInternetFile(void* /*request*/, void* /*buffer*/, uint32_t /*bufferBytes*/, uint32_t& bytesRead) {
    bytesRead = 0;
    return false;
}

void* OpenExclusiveWriteFile(const std::string& /*pathUtf8*/) {
    return nullptr;
}

bool WriteFileBytes(void* /*fileHandle*/, const void* /*bytes*/, uint32_t /*byteCount*/) {
    return false;
}

void CloseFileHandle(void* /*fileHandle*/) {
}

bool CanOpenExclusiveWritePath(const std::string& /*pathUtf8*/) {
    return true;
}

ProcessImagePathResult ReadProcessImagePath(uint32_t /*processId*/) {
    ProcessImagePathResult result;
    result.status = ProcessImagePathStatus::Unsupported;
    return result;
}

std::string GetMachineId() {
    io_service_t platformExpert = IOServiceGetMatchingService(
        kIOMainPortDefault, IOServiceMatching("IOPlatformExpertDevice"));
    if (!platformExpert) return "unknown-machine";

    CFStringRef serialRef = (CFStringRef)IORegistryEntryCreateCFProperty(
        platformExpert, CFSTR(kIOPlatformUUIDKey), kCFAllocatorDefault, 0);
    IOObjectRelease(platformExpert);

    if (!serialRef) return "unknown-machine";

    char buf[256] = {};
    CFStringGetCString(serialRef, buf, sizeof(buf), kCFStringEncodingUTF8);
    CFRelease(serialRef);
    return std::string(buf);
}

void OpenInFileManager(const std::string& pathUtf8) {
    @autoreleasepool {
        NSString* nsPath = [NSString stringWithUTF8String:pathUtf8.c_str()];
        NSURL* url = [NSURL fileURLWithPath:nsPath];
        BOOL isDir = NO;
        if ([[NSFileManager defaultManager] fileExistsAtPath:nsPath isDirectory:&isDir] && !isDir) {
            [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[url]];
        } else {
            [[NSWorkspace sharedWorkspace] openURL:url];
        }
    }
}

void OpenUrl(const std::string& url) {
    @autoreleasepool {
        NSString* nsUrl = [NSString stringWithUTF8String:url.c_str()];
        [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:nsUrl]];
    }
}

int ShowMessageBox(void* /*ownerWindow*/,
                   const wchar_t* message,
                   const wchar_t* title,
                   unsigned int flags) {
    constexpr unsigned int kMbIconError = 0x00000010U;
    constexpr unsigned int kMbIconWarning = 0x00000030U;
    @autoreleasepool {
        NSString* nsMessage = [NSString stringWithUTF8String:
            TextEncoding::WideToUtf8Permissive(message ? std::wstring_view(message) : std::wstring_view{}).c_str()];
        NSString* nsTitle = [NSString stringWithUTF8String:
            TextEncoding::WideToUtf8Permissive(title ? std::wstring_view(title) : std::wstring_view{}).c_str()];
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = nsTitle ?: @"";
        alert.informativeText = nsMessage ?: @"";
        if ((flags & kMbIconWarning) == kMbIconWarning) {
            alert.alertStyle = NSAlertStyleWarning;
        } else if ((flags & kMbIconError) == kMbIconError) {
            alert.alertStyle = NSAlertStyleCritical;
        } else {
            alert.alertStyle = NSAlertStyleInformational;
        }
        [alert addButtonWithTitle:@"OK"];
        const NSModalResponse response = [alert runModal];
        return response == NSAlertFirstButtonReturn ? 1 : 0;
    }
}

bool LaunchProcess(const std::string& exePathUtf8, const std::string& argsUtf8) {
    @autoreleasepool {
        NSString* path = [NSString stringWithUTF8String:exePathUtf8.c_str()];
        NSTask* task = [[NSTask alloc] init];
        [task setExecutableURL:[NSURL fileURLWithPath:path]];
        if (!argsUtf8.empty()) {
            NSString* args = [NSString stringWithUTF8String:argsUtf8.c_str()];
            [task setArguments:[args componentsSeparatedByString:@" "]];
        }
        NSError* error = nil;
        return [task launchAndReturnError:&error];
    }
}

uint64_t MonotonicMilliseconds() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

uint64_t CurrentProcessId() {
    return static_cast<uint64_t>(getpid());
}

bool CurrentProcessIsElevated() {
    return false;
}

bool WaitForNativeThreadHandle(void* /*threadHandle*/, uint32_t /*timeoutMilliseconds*/) {
    return false;
}

bool AcquireNamedMutex(const wchar_t* /*name*/, void*& ownedHandle,
                       bool& alreadyExisted, bool& abandoned) {
    ownedHandle = nullptr;
    alreadyExisted = false;
    abandoned = false;
    return false;
}

void ReleaseNamedMutex(void* /*ownedHandle*/) {}

uint32_t GetModuleFileNameBuffer(void* /*moduleHandle*/, wchar_t* /*buffer*/, uint32_t /*capacity*/) {
    return 0;
}

uint32_t GetTempPathBuffer(wchar_t* /*buffer*/, uint32_t /*capacity*/) {
    return 0;
}

void* OpenCrashFile(const wchar_t* /*path*/, bool /*append*/) {
    return nullptr;
}

void OpenCrashReportFolder(const wchar_t* /*path*/) noexcept {
}

void* CurrentProcessHandle() {
    return nullptr;
}

bool WideToUtf8Buffer(const wchar_t* /*value*/, char* /*buffer*/, uint32_t /*capacity*/) {
    return false;
}

ProcessMemoryUsageResult QueryCurrentProcessMemoryUsage() {
    task_vm_info_data_t usage{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&usage), &count) !=
            KERN_SUCCESS || count < TASK_VM_INFO_REV1_COUNT || usage.phys_footprint == 0) {
        return {ProcessMemoryUsageStatus::QueryFailed, 0};
    }
    return {ProcessMemoryUsageStatus::Success, usage.phys_footprint};
}

std::optional<ProcessCpuTimeResult> QueryCurrentProcessCpuTime() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return {};

    const auto processorCount = std::thread::hardware_concurrency();
    if (processorCount == 0) return {};

    const auto ticks = [](const timeval& time) {
        return static_cast<uint64_t>(time.tv_sec) * 10000000 +
               static_cast<uint64_t>(time.tv_usec) * 10;
    };
    return ProcessCpuTimeResult{ticks(usage.ru_utime) + ticks(usage.ru_stime), processorCount};
}

void CloseNativeHandle(void* /*handle*/) {}

uint32_t LastSystemError() {
    return 0;
}

void EnumerateTopLevelWindows(WindowEnumerationCallback, void*) {
}

void RequestWindowClose(void* /*windowHandle*/) {
}

int WindowClassName(void* /*windowHandle*/, char* /*buffer*/, int /*capacity*/) {
    return 0;
}

uint64_t WindowProcessId(void* /*windowHandle*/) {
    return 0;
}

uint32_t WindowThreadId(void* /*windowHandle*/) {
    return 0;
}

bool WindowIsValid(void* /*windowHandle*/) {
    return false;
}

bool WindowIsVisible(void* /*windowHandle*/) {
    return false;
}

bool WindowSetForeground(void* /*windowHandle*/) {
    return false;
}

bool WindowShow(void* /*windowHandle*/, int /*command*/) {
    return false;
}

ProcessImageLookupResult FindProcessByImageName(
    const std::string& /*imageNameUtf8*/,
    const std::string& /*preferredExecutablePathUtf8*/) {
    ProcessImageLookupResult result;
    result.status = ProcessImageLookupStatus::Unsupported;
    return result;
}

RegisteredExecutablePathResult ReadRegisteredExecutablePath(
    RegisteredExecutableScope, const std::string&) {
    RegisteredExecutablePathResult result;
    result.status = RegisteredExecutablePathStatus::Unsupported;
    result.systemError = 0;
    return result;
}

RegistryStringResult ReadRegistryString(
    RegistryHive hive,
    const std::string& subkeyUtf8,
    const std::string& valueNameUtf8) {
    RegistryStringResult result;
    if (subkeyUtf8.empty() || subkeyUtf8.find('\0') != std::string::npos ||
        valueNameUtf8.find('\0') != std::string::npos) {
        result.status = RegistryStringStatus::InvalidArgument;
        return result;
    }
    if (hive != RegistryHive::CurrentUser && hive != RegistryHive::LocalMachine) {
        result.status = RegistryStringStatus::InvalidArgument;
        return result;
    }
    if (TextEncoding::Utf8ToWideStrict(subkeyUtf8).empty() ||
        (!valueNameUtf8.empty() &&
         TextEncoding::Utf8ToWideStrict(valueNameUtf8).empty())) {
        result.status = RegistryStringStatus::EncodingFailed;
        return result;
    }
    result.status = RegistryStringStatus::Unsupported;
    return result;
}

bool WriteRegistryString(
    RegistryHive hive,
    const std::string& subkeyUtf8,
    const std::string& valueNameUtf8,
    const std::string& valueUtf8) {
    if (subkeyUtf8.empty() || subkeyUtf8.find('\0') != std::string::npos ||
        valueNameUtf8.find('\0') != std::string::npos ||
        valueUtf8.find('\0') != std::string::npos) {
        return false;
    }
    if (hive != RegistryHive::CurrentUser && hive != RegistryHive::LocalMachine) {
        return false;
    }
    if (TextEncoding::Utf8ToWideStrict(subkeyUtf8).empty() ||
        (!valueNameUtf8.empty() && TextEncoding::Utf8ToWideStrict(valueNameUtf8).empty()) ||
        (!valueUtf8.empty() && TextEncoding::Utf8ToWideStrict(valueUtf8).empty())) {
        return false;
    }
    return false;
}

bool DeleteRegistryValue(
    RegistryHive hive,
    const std::string& subkeyUtf8,
    const std::string& valueNameUtf8) {
    if (subkeyUtf8.empty() || subkeyUtf8.find('\0') != std::string::npos ||
        valueNameUtf8.find('\0') != std::string::npos) {
        return false;
    }
    if (hive != RegistryHive::CurrentUser && hive != RegistryHive::LocalMachine) {
        return false;
    }
    if (TextEncoding::Utf8ToWideStrict(subkeyUtf8).empty() ||
        (!valueNameUtf8.empty() && TextEncoding::Utf8ToWideStrict(valueNameUtf8).empty())) {
        return false;
    }
    return false;
}

void NotifyShellAssociationsChanged() {
}
std::uint32_t RefreshPinnedTaskbarIcons(bool) {
    return 0;
}
RegistryStringResult QueryEffectiveFileAssociation(const std::string& extensionUtf8) {
    RegistryStringResult result;
    if (extensionUtf8.empty() || extensionUtf8.find(' ') != std::string::npos) {
        result.status = RegistryStringStatus::InvalidArgument;
        return result;
    }
    if (TextEncoding::Utf8ToWideStrict(extensionUtf8).empty()) {
        result.status = RegistryStringStatus::EncodingFailed;
        return result;
    }
    result.status = RegistryStringStatus::Unsupported;
    return result;
}

bool LaunchDefaultAppsSettings() {
    return false;
}


EnvironmentStringResult ReadEnvironmentVariable(const std::string& nameUtf8) {
    EnvironmentStringResult result;
    if (nameUtf8.empty() || nameUtf8.find('\0') != std::string::npos) {
        result.status = EnvironmentStringStatus::InvalidArgument;
        return result;
    }
    if (TextEncoding::Utf8ToWideStrict(nameUtf8).empty()) {
        result.status = EnvironmentStringStatus::EncodingFailed;
        return result;
    }
    const char* value = getenv(nameUtf8.c_str());
    if (!value) {
        result.status = EnvironmentStringStatus::NotFound;
        return result;
    }
    result.valueUtf8 = value;
    if (!result.valueUtf8.empty() &&
        TextEncoding::Utf8ToWideStrict(result.valueUtf8).empty()) {
        result.valueUtf8.clear();
        result.status = EnvironmentStringStatus::EncodingFailed;
        return result;
    }
    result.status = EnvironmentStringStatus::Success;
    return result;
}

EnvironmentStringResult ExpandEnvironmentVariables(const std::string&) {
    EnvironmentStringResult result;
    result.status = EnvironmentStringStatus::Unsupported;
    result.systemError = 0;
    return result;
}

void SleepMilliseconds(uint32_t milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

ElevatedProcessWaitResult RunElevatedProcessAndWait(
    const ElevatedProcessWaitOptions& /*options*/) {
    ElevatedProcessWaitResult result;
    result.status = ElevatedProcessWaitStatus::Unsupported;
    return result;
}

void InitThreadCom() {
    // No COM on macOS
}

void UninitThreadCom() {
    // No COM on macOS
}

void SetThreadBackgroundPriority() {
    pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
}

void SetThreadBackgroundMode(bool enable) {
    thread_local qos_class_t savedQos = QOS_CLASS_UNSPECIFIED;
    thread_local int savedPriority = 0;
    if (enable) {
        if (pthread_get_qos_class_np(pthread_self(), &savedQos, &savedPriority) != 0)
            savedQos = QOS_CLASS_UNSPECIFIED;
        SetThreadBackgroundPriority();
    } else {
        const bool hasSavedQos = savedQos != QOS_CLASS_UNSPECIFIED;
        pthread_set_qos_class_self_np(hasSavedQos ? savedQos : QOS_CLASS_DEFAULT,
                                      hasSavedQos ? savedPriority : 0);
    }
}

std::string OpenFileDialog(void* /*ownerWindow*/, const std::string& title, const std::string& filter) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
        [panel setCanChooseFiles:YES];
        [panel setCanChooseDirectories:NO];
        if ([panel runModal] == NSModalResponseOK) {
            return std::string([[[panel URL] path] UTF8String]);
        }
    }
    return "";
}

std::string SaveFileDialog(void* /*ownerWindow*/, const std::string& title, const std::string& filter,
                           const std::string& initialDirectory, bool /*confirmOverwrite*/,
                           const std::string& initialName) {
    @autoreleasepool {
        NSSavePanel* panel = [NSSavePanel savePanel];
        [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
        if (!initialName.empty()) {
            NSString* name = [NSString stringWithUTF8String:initialName.c_str()];
            if (name)
                [panel setNameFieldStringValue:name];
        }
        if (!initialDirectory.empty()) {
            NSString* initial = [NSString stringWithUTF8String:initialDirectory.c_str()];
            if (initial)
                [panel setDirectoryURL:[NSURL fileURLWithPath:initial isDirectory:YES]];
        }
        if ([panel runModal] == NSModalResponseOK) {
            return std::string([[[panel URL] path] UTF8String]);
        }
    }
    return "";
}

std::string BrowseFolderDialog(void* /*ownerWindow*/, const std::string& title,
                               const std::string& initialPathUtf8) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
        [panel setCanChooseFiles:NO];
        [panel setCanChooseDirectories:YES];
        if (!initialPathUtf8.empty()) {
            NSString* initialPath = [NSString stringWithUTF8String:initialPathUtf8.c_str()];
            if (initialPath != nil) {
                [panel setDirectoryURL:[NSURL fileURLWithPath:initialPath]];
            }
        }
        if ([panel runModal] == NSModalResponseOK) {
            return std::string([[[panel URL] path] UTF8String]);
        }
    }
    return "";
}

std::string BrowseFolderDialogModern(void* ownerWindow, const std::string& title) {
    return BrowseFolderDialog(ownerWindow, title, "");
}

std::string GetAppDataDir() {
    @autoreleasepool {
        NSArray* paths = NSSearchPathForDirectoriesInDomains(
            NSApplicationSupportDirectory, NSUserDomainMask, YES);
        if ([paths count] > 0) {
            NSString* appSupport = [paths objectAtIndex:0];
            NSString* auroDir = [appSupport stringByAppendingPathComponent:@"ArisAudio"];
            return std::string([auroDir UTF8String]);
        }
    }
    return ".";
}

UserDataDirectoryResult GetRoamingAppDataDirectory() {
    UserDataDirectoryResult result;
    @autoreleasepool {
        NSArray* paths = NSSearchPathForDirectoriesInDomains(
            NSApplicationSupportDirectory, NSUserDomainMask, YES);
        if ([paths count] == 0) {
            result.status = UserDataDirectoryStatus::QueryFailed;
            return result;
        }
        NSString* appSupport = [paths objectAtIndex:0];
        const char* utf8 = appSupport ? [appSupport UTF8String] : nullptr;
        if (!utf8 || utf8[0] == '\0') {
            result.status = UserDataDirectoryStatus::EncodingFailed;
            return result;
        }
        result.pathUtf8 = utf8;
        result.status = UserDataDirectoryStatus::Success;
    }
    return result;
}

std::string GetExeDir() {
    @autoreleasepool {
        NSString* path = [[NSBundle mainBundle] executablePath];
        NSString* dir = [path stringByDeletingLastPathComponent];
        return std::string([dir UTF8String]);
    }
}

std::string GetTempDirectory() {
    @autoreleasepool {
        NSString* base = NSTemporaryDirectory();
        const char* utf8 = base ? [base UTF8String] : nullptr;
        return utf8 ? std::string(utf8) : std::string();
    }
}

std::string GetTempDragDirectory() {
    @autoreleasepool {
        NSString* base = NSTemporaryDirectory();
        if (!base) return {};
        NSString* drag = [base stringByAppendingPathComponent:@"Auro_Drag"];
        [[NSFileManager defaultManager] createDirectoryAtPath:drag
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        const char* utf8 = [drag UTF8String];
        return utf8 ? std::string(utf8) + "/" : std::string();
    }
}

} // namespace Platform

#endif // __APPLE__
