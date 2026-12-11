#include "file_watcher.h"

#ifdef _WIN32
#include <windows.h>
#include <fileapi.h>
#include <winbase.h>
#elif defined(__APPLE__)
#include <CoreServices/CoreServices.h>
#include <sys/stat.h>
#include <cerrno>
#include <filesystem>
#else
#include <sys/inotify.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#include <algorithm>

#include "DiagnosticsLogger.h"

#ifdef _WIN32

struct FileSystemWatcher::WatchInfo {
    HANDLE hDir = INVALID_HANDLE_VALUE;
    std::string path;
    OVERLAPPED overlapped = {};
    std::vector<uint8_t> buffer;
    std::atomic<bool> removed{false};
    std::atomic<bool> ioPending{false};
};

struct FileSystemWatcher::CompletionPortState {
    HANDLE handle = INVALID_HANDLE_VALUE;
};

#endif

FileSystemWatcher::FileSystemWatcher() {
#ifdef _WIN32
    m_completionPort = std::make_unique<CompletionPortState>();
    m_completionPort->handle = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
#endif
}

FileSystemWatcher::~FileSystemWatcher() {
    stop();
#ifdef _WIN32
    if (m_completionPort->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(m_completionPort->handle);
        m_completionPort->handle = INVALID_HANDLE_VALUE;
    }
#endif
}

bool FileSystemWatcher::addWatchDirectory(const std::string& directoryPath) {
    if (directoryPath.empty()) return false;

#ifdef _WIN32
    std::lock_guard<std::mutex> lock(m_watchesMutex);

    for (const auto& watch : m_watches) {
        if (watch && watch->path == directoryPath && !watch->removed.load()) {
            return true; // 已存在
        }
    }

    auto watch = std::make_shared<WatchInfo>();
    watch->path = directoryPath;
    watch->buffer.resize(64 * 1024); // 64KB
    watch->removed.store(false);
    watch->ioPending.store(false);

    // 如果 watcher 已经在运行，则立即 setup
    if (m_running.load()) {
        if (!setupWatch(*watch)) {
            return false;
        }
    }

    m_watches.push_back(watch);
    return true;
#elif defined(__APPLE__)
    std::lock_guard<std::mutex> lock(m_macWatchesMutex);
    if (std::find(m_macWatchPaths.begin(), m_macWatchPaths.end(), directoryPath) == m_macWatchPaths.end()) {
        m_macWatchPaths.push_back(directoryPath);
        m_macWatchesChanged.notify_one();
    }
    return true;
#else
    return false;
#endif
}

bool FileSystemWatcher::removeWatchDirectory(const std::string& directoryPath) {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(m_watchesMutex);

    auto it = std::find_if(
        m_watches.begin(),
        m_watches.end(),
        [&](const std::shared_ptr<WatchInfo>& w) {
            return w && w->path == directoryPath;
        });

    if (it == m_watches.end()) {
        return false;
    }

    std::shared_ptr<WatchInfo> watch = *it;
    watch->removed.store(true);

    // 只 cancel，不立刻 free；completion 可能晚到
    if (watch->hDir != INVALID_HANDLE_VALUE) {
        CancelIoEx(watch->hDir, &watch->overlapped);
    }

    m_retiredWatches.push_back(watch);
    m_watches.erase(it);
    return true;
#elif defined(__APPLE__)
    std::lock_guard<std::mutex> lock(m_macWatchesMutex);
    auto it = std::find(m_macWatchPaths.begin(), m_macWatchPaths.end(), directoryPath);
    if (it == m_macWatchPaths.end()) return false;
    m_macWatchPaths.erase(it);
    m_macWatchesChanged.notify_one();
    return true;
#else
    return false;
#endif
}

void FileSystemWatcher::setEventCallback(EventCallback callback) {
    std::lock_guard<std::mutex> lock(m_callbackMutex);
    m_callback = std::move(callback);
}

bool FileSystemWatcher::start() {
    if (m_running.load()) return true;

#if defined(__APPLE__)
    m_running.store(true);
    m_watchThread = std::thread(&FileSystemWatcher::watchThreadProc, this);
    return true;
#elif !defined(_WIN32)
    return false;
#else
    if (m_completionPort->handle == INVALID_HANDLE_VALUE) {
        m_completionPort->handle = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
        if (m_completionPort->handle == INVALID_HANDLE_VALUE) {
            return false;
        }
    }

    m_running.store(true);

    {
        std::lock_guard<std::mutex> lock(m_watchesMutex);

        for (auto& watch : m_watches) {
            if (!watch) continue;
            watch->removed.store(false);

            if (watch->hDir == INVALID_HANDLE_VALUE) setupWatch(*watch);
        }
    }

    m_watchThread = std::thread(&FileSystemWatcher::watchThreadProc, this);
    return true;
#endif
}

void FileSystemWatcher::stop() {
    if (!m_running.load()) return;

    m_running.store(false);

#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(m_watchesMutex);

        for (auto& watch : m_watches) {
            if (watch && watch->hDir != INVALID_HANDLE_VALUE) {
                CancelIoEx(watch->hDir, &watch->overlapped);
            }
        }

        for (auto& watch : m_retiredWatches) {
            if (!watch) continue;
            watch->removed.store(true);
            if (watch->hDir != INVALID_HANDLE_VALUE) {
                CancelIoEx(watch->hDir, &watch->overlapped);
            }
        }
    }

    if (m_completionPort->handle != INVALID_HANDLE_VALUE) {
        PostQueuedCompletionStatus(m_completionPort->handle, 0, 0, nullptr);
    }
#elif defined(__APPLE__)
    std::lock_guard<std::mutex> lock(m_macWatchesMutex);
    m_macWatchesChanged.notify_one();
#endif

    if (m_watchThread.joinable()) {
        m_watchThread.join();
    }

#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(m_watchesMutex);

        // active watches：关闭句柄，但保留配置，方便下次 start() 重建
        for (auto& watch : m_watches) {
            if (watch) cleanupWatch(*watch);
        }

        // retired watches：现在可以真正回收
        for (auto& watch : m_retiredWatches) {
            if (watch) cleanupWatch(*watch);
        }
        m_retiredWatches.clear();
    }

    // 重建 completion port，避免 stop 前的旧 completion 污染下次 start
    if (m_completionPort->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(m_completionPort->handle);
        m_completionPort->handle = INVALID_HANDLE_VALUE;
    }
#endif
}

#ifdef _WIN32

bool FileSystemWatcher::setupWatch(WatchInfo& watch) {
    std::wstring widePath;
    int size = MultiByteToWideChar(CP_UTF8, 0, watch.path.c_str(), -1, nullptr, 0);
    if (size <= 0) return false;

    widePath.resize(size - 1);
    MultiByteToWideChar(CP_UTF8, 0, watch.path.c_str(), -1, &widePath[0], size);

    watch.hDir = CreateFileW(
        widePath.c_str(),
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr
    );

    if (watch.hDir == INVALID_HANDLE_VALUE) {
        DIAG_ACTION_FMT("Watcher", "CreateFileW failed for watch root: %s", watch.path.c_str());
        return false;
    }

    // 这里的 &watch 现在是 shared_ptr 持有的堆对象地址，稳定
    if (CreateIoCompletionPort(
            watch.hDir,
            m_completionPort->handle,
            reinterpret_cast<ULONG_PTR>(&watch),
            0) == nullptr) {
        DIAG_ACTION_FMT("Watcher", "CreateIoCompletionPort bind failed: %s", watch.path.c_str());
        CloseHandle(watch.hDir);
        watch.hDir = INVALID_HANDLE_VALUE;
        return false;
    }

    if (!issueRead(watch)) {
        DIAG_ACTION_FMT("Watcher", "Initial ReadDirectoryChangesW failed: %s", watch.path.c_str());
        CloseHandle(watch.hDir);
        watch.hDir = INVALID_HANDLE_VALUE;
        return false;
    }

    return true;
}

bool FileSystemWatcher::issueRead(WatchInfo& watch) {
    if (watch.removed.load()) return false;
    if (watch.hDir == INVALID_HANDLE_VALUE) return false;

    ZeroMemory(&watch.overlapped, sizeof(watch.overlapped));

    DWORD bytesReturned = 0;
    BOOL ok = ReadDirectoryChangesW(
        watch.hDir,
        watch.buffer.data(),
        static_cast<DWORD>(watch.buffer.size()),
        TRUE, // 递归监听子目录
        FILE_NOTIFY_CHANGE_FILE_NAME |
        FILE_NOTIFY_CHANGE_DIR_NAME |
        FILE_NOTIFY_CHANGE_ATTRIBUTES |
        FILE_NOTIFY_CHANGE_SIZE |
        FILE_NOTIFY_CHANGE_LAST_WRITE |
        FILE_NOTIFY_CHANGE_CREATION,
        &bytesReturned,
        &watch.overlapped,
        nullptr
    );

    if (!ok) {
        DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            watch.ioPending.store(false);
            DIAG_ACTION_FMT(
                "Watcher",
                "ReadDirectoryChangesW failed immediately. path=%s err=%lu",
                watch.path.c_str(),
                static_cast<unsigned long>(err));
            return false;
        }
    }

    watch.ioPending.store(true);
    return true;
}

void FileSystemWatcher::cleanupWatch(WatchInfo& watch) {
    if (watch.hDir != INVALID_HANDLE_VALUE) {
        if (watch.ioPending.load()) {
            CancelIoEx(watch.hDir, &watch.overlapped);
        }
        CloseHandle(watch.hDir);
        watch.hDir = INVALID_HANDLE_VALUE;
    }

    watch.ioPending.store(false);
    ZeroMemory(&watch.overlapped, sizeof(watch.overlapped));
}

void FileSystemWatcher::rearmWatch(WatchInfo& watch) {
    std::lock_guard<std::mutex> lock(m_watchesMutex);
    if (m_running.load() && !watch.removed.load() && !issueRead(watch)) cleanupWatch(watch);
}

void FileSystemWatcher::retryUnavailableWatches() {
    std::vector<std::shared_ptr<WatchInfo>> recovered;
    {
        std::lock_guard<std::mutex> lock(m_watchesMutex);
        if (!m_running.load()) return;
        for (const auto& watch : m_watches) {
            if (watch && !watch->removed.load() && watch->hDir == INVALID_HANDLE_VALUE &&
                setupWatch(*watch))
                recovered.push_back(watch);
        }
    }
    for (const auto& watch : recovered) {
        if (m_running.load() && !watch->removed.load())
            emitNeedRescan(*watch, "watch-reconnected");
    }
}

void FileSystemWatcher::emitNeedRescan(const WatchInfo& watch, const char* reason) {
    EventCallback callbackCopy;
    {
        std::lock_guard<std::mutex> callbackLock(m_callbackMutex);
        callbackCopy = m_callback;
    }

    DIAG_ACTION_FMT("Watcher", "NeedRescan root=%s reason=%s", watch.path.c_str(), reason ? reason : "");

    if (!callbackCopy) return;

    FileEvent ev;
    ev.type = EventType::NeedRescan;
    ev.path = watch.path;   // 根目录
    ev.oldPath.clear();
    ev.isDirectory = true;  // 仅对 NeedRescan，这个字段有明确语义

    callbackCopy(ev);
}

void FileSystemWatcher::watchThreadProc() {
    constexpr auto retryInterval = std::chrono::seconds(1);
    auto retryAfter = std::chrono::steady_clock::now() + retryInterval;
    while (m_running.load()) {
        flushCoalescedEvents();
        if (std::chrono::steady_clock::now() >= retryAfter) {
            retryUnavailableWatches();
            retryAfter = std::chrono::steady_clock::now() + retryInterval;
        }
        DWORD bytesTransferred = 0;
        ULONG_PTR completionKey = 0;
        OVERLAPPED* overlapped = nullptr;

        BOOL success = GetQueuedCompletionStatus(
            m_completionPort->handle,
            &bytesTransferred,
            &completionKey,
            &overlapped,
            m_coalesceWindowMs > 0 ? static_cast<DWORD>(m_coalesceWindowMs) : 1000
        );

        const DWORD error = success ? ERROR_SUCCESS : GetLastError();
        if (!success && error == WAIT_TIMEOUT) continue;

        // 显式退出信号
        if (completionKey == 0 && overlapped == nullptr) {
            break;
        }

        WatchInfo* watch = reinterpret_cast<WatchInfo*>(completionKey);

        if (!success) {
            if (watch != nullptr) {
                watch->ioPending.store(false);

                // 关键：明确拦截缓冲区溢出，不能静默跳过
                if (!watch->removed.load() && error == ERROR_NOTIFY_ENUM_DIR) {
                    DIAG_ACTION_FMT(
                        "Watcher",
                        "CRITICAL: Buffer overflow on %s. Rescan required.",
                        watch->path.c_str());
                    emitNeedRescan(*watch, "ERROR_NOTIFY_ENUM_DIR");
                } else if (error != ERROR_OPERATION_ABORTED) {
                    DIAG_ACTION_FMT(
                        "Watcher",
                        "GetQueuedCompletionStatus failed. path=%s err=%lu",
                        watch->path.c_str(),
                        static_cast<unsigned long>(error));
                }

                rearmWatch(*watch);
            }

            continue;
        }

        if (watch == nullptr) {
            continue;
        }

        watch->ioPending.store(false);

        // 已退休的 watch：忽略晚到 completion，不重新 arm
        if (watch->removed.load()) {
            continue;
        }

        // 某些环境下，success == TRUE 但 bytesTransferred == 0，也不能静默吞掉
        if (bytesTransferred == 0) {
            DIAG_ACTION_FMT(
                "Watcher",
                "WARNING: Zero bytes transferred on %s (possible overflow/drop).",
                watch->path.c_str());
            emitNeedRescan(*watch, "zero-bytes-completion");
        } else {
            processWindowsEvents(*watch);
        }

        rearmWatch(*watch);
    }
}

void FileSystemWatcher::processWindowsEvents(WatchInfo& watch) {
    FILE_NOTIFY_INFORMATION* pNotify =
        reinterpret_cast<FILE_NOTIFY_INFORMATION*>(watch.buffer.data());

    std::vector<FileEvent> events;
    events.reserve(32);

    std::string pendingOldPath;

    do {
        FileEvent event;
        event.isDirectory = false; // 重要：watcher 不做 stat，交给下游 worker
        event.oldPath.clear();

        int utf8Size = WideCharToMultiByte(
            CP_UTF8,
            0,
            pNotify->FileName,
            pNotify->FileNameLength / sizeof(WCHAR),
            nullptr,
            0,
            nullptr,
            nullptr);

        if (utf8Size > 0) {
            std::string fileName(utf8Size, 0);
            WideCharToMultiByte(
                CP_UTF8,
                0,
                pNotify->FileName,
                pNotify->FileNameLength / sizeof(WCHAR),
                &fileName[0],
                utf8Size,
                nullptr,
                nullptr);

            std::string fullPath = watch.path;
            if (!fullPath.empty() && fullPath.back() != '\\' && fullPath.back() != '/') {
                fullPath += "\\";
            }
            fullPath += fileName;

            event.path = fullPath;
            bool shouldEmit = false;

            switch (pNotify->Action) {
                case FILE_ACTION_ADDED:
                    event.type = EventType::FileAdded;
                    shouldEmit = true;
                    break;

                case FILE_ACTION_REMOVED:
                    event.type = EventType::FileDeleted;
                    shouldEmit = true;
                    break;

                case FILE_ACTION_MODIFIED:
                    event.type = EventType::FileModified;
                    shouldEmit = true;
                    break;

                case FILE_ACTION_RENAMED_OLD_NAME:
                    pendingOldPath = fullPath;
                    break;

                case FILE_ACTION_RENAMED_NEW_NAME:
                    if (!pendingOldPath.empty()) {
                        event.type = EventType::FileRenamed;
                        event.oldPath = pendingOldPath;
                        event.path = fullPath;
                        pendingOldPath.clear();
                        shouldEmit = true;
                    } else {
                        // Treat an unmatched NEW_NAME as an added file.
                        event.type = EventType::FileAdded;
                        shouldEmit = true;
                    }
                    break;

                default:
                    break;
            }

            if (shouldEmit) {
                events.push_back(std::move(event));
            }
        }

        if (pNotify->NextEntryOffset == 0) {
            break;
        }

        pNotify = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(
            reinterpret_cast<uint8_t*>(pNotify) + pNotify->NextEntryOffset);

    } while (true);

    // 缓冲截断 / 跨批 rename：只记日志，不盲发 delete
    if (!pendingOldPath.empty()) {
        DIAG_ACTION_FMT(
            "Watcher",
            "Orphan OLD_NAME detected, skip blind delete for safety: %s",
            pendingOldPath.c_str());
    }

    // 解锁后批量回调
    for (const auto& ev : events) {
        if (ev.type == EventType::FileDeleted || ev.type == EventType::FileRenamed) {
            std::lock_guard<std::mutex> lock(m_coalesceMutex);
            m_pendingModified.erase(ev.type == EventType::FileDeleted ? ev.path : ev.oldPath);
        }
        coalesceAndEmit(ev);
    }
}

#endif // _WIN32

// 事件合并节流 (F-023)

void FileSystemWatcher::coalesceAndEmit(const FileEvent& event) {
    if (m_coalesceWindowMs <= 0) {
        // 不合并，直接回调
        std::lock_guard<std::mutex> lk(m_callbackMutex);
        if (m_callback) m_callback(event);
        return;
    }

    // 只合并 FileModified 事件
    if (event.type != EventType::FileModified) {
        // 非 Modified 事件直接发出
        flushCoalescedEvents(); // 先刷掉 pending
        std::lock_guard<std::mutex> lk(m_callbackMutex);
        if (m_callback) m_callback(event);
        return;
    }

    std::lock_guard<std::mutex> lk(m_coalesceMutex);
    auto now = std::chrono::steady_clock::now();
    auto it = m_pendingModified.find(event.path);
    if (it == m_pendingModified.end()) {
        m_pendingModified[event.path] = now;
    }
    // 已有 pending，忽略（合并）
}

void FileSystemWatcher::flushCoalescedEvents() {
    if (m_coalesceWindowMs <= 0) return;

    std::vector<std::string> ready;
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(m_coalesceMutex);
        for (auto it = m_pendingModified.begin(); it != m_pendingModified.end(); ) {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second).count();
            if (elapsed >= m_coalesceWindowMs) {
                ready.push_back(it->first);
                it = m_pendingModified.erase(it);
            } else {
                ++it;
            }
        }
    }

    if (!ready.empty()) {
        std::lock_guard<std::mutex> lk(m_callbackMutex);
        if (m_callback) {
            for (const auto& path : ready) {
                FileEvent ev;
                ev.type = EventType::FileModified;
                ev.path = path;
                m_callback(ev);
            }
        }
    }
}

// macOS FSEvents implementation (F-031)

#ifdef __APPLE__

void FileSystemWatcher::processAppleEvents(const std::string& root, const std::string& nativeRoot,
                                          size_t count, const char* const paths[], const uint32_t flags[]) {
    constexpr uint32_t structural = kFSEventStreamEventFlagItemCreated |
                                    kFSEventStreamEventFlagItemRemoved |
                                    kFSEventStreamEventFlagItemRenamed;
    constexpr uint32_t dropped = kFSEventStreamEventFlagMustScanSubDirs |
                                 kFSEventStreamEventFlagUserDropped |
                                 kFSEventStreamEventFlagKernelDropped |
                                 kFSEventStreamEventFlagEventIdsWrapped;
    for (size_t index = 0; index < count; ++index) {
        if ((flags[index] & dropped) != 0) {
            coalesceAndEmit({EventType::NeedRescan, root, {}, true});
            return;
        }
    }

    namespace fs = std::filesystem;
    bool rescan = false;
    for (size_t index = 0; index < count; ++index) {
        if ((flags[index] & (structural | kFSEventStreamEventFlagItemModified)) == 0) continue;

        const fs::path relative = fs::path(paths[index]).lexically_relative(nativeRoot);
        if (relative.empty() || relative == "." || *relative.begin() == "..") continue;
        if ((flags[index] & kFSEventStreamEventFlagItemIsDir) != 0) {
            rescan |= (flags[index] & structural) != 0;
            continue;
        }
        const auto path = (fs::path(root) / relative).string();
        struct stat info {};
        if (stat(path.c_str(), &info) == 0) {
            if (S_ISREG(info.st_mode))
                coalesceAndEmit({(flags[index] & structural) ? EventType::FileAdded : EventType::FileModified,
                                 path, {}, false});
        } else if ((flags[index] & structural) != 0 && (errno == ENOENT || errno == ENOTDIR)) {
            coalesceAndEmit({EventType::FileDeleted, path, {}, false});
        }
    }
    if (rescan) coalesceAndEmit({EventType::NeedRescan, root, {}, true});
}

void FileSystemWatcher::watchThreadProc() {
    struct Watch {
        FileSystemWatcher* watcher;
        std::string root;
        std::string nativeRoot;
        FSEventStreamRef stream = nullptr;
        dev_t device = 0;
        ino_t inode = 0;
        bool needsRescan = false;
        bool invalidated = false;
    };

    const auto callback = +[](ConstFSEventStreamRef, void* context, size_t count, void* paths,
                              const FSEventStreamEventFlags flags[], const FSEventStreamEventId[]) {
        auto& watch = *static_cast<Watch*>(context);
        if (watch.invalidated || !watch.watcher->isRunning()) return;
        struct stat info {};
        if (stat(watch.root.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) ||
            watch.device != info.st_dev || watch.inode != info.st_ino ||
            std::any_of(flags, flags + count, [](uint32_t flag) {
                return (flag & (kFSEventStreamEventFlagRootChanged | kFSEventStreamEventFlagUnmount)) != 0;
            })) {
            watch.invalidated = true;
        } else {
            watch.watcher->processAppleEvents(watch.root, watch.nativeRoot, count,
                                              static_cast<const char* const*>(paths), flags);
        }
    };
    const auto closeStream = [](Watch& watch) {
        if (!watch.stream) return;
        FSEventStreamStop(watch.stream);
        FSEventStreamInvalidate(watch.stream);
        FSEventStreamRelease(watch.stream);
        watch.stream = nullptr;
    };

    const auto loop = CFRunLoopGetCurrent();
    std::unordered_map<std::string, Watch> watches;
    bool firstPass = true;
    while (m_running.load()) {
        std::vector<std::string> roots;
        {
            std::lock_guard<std::mutex> lock(m_macWatchesMutex);
            roots = m_macWatchPaths;
        }
        for (auto iter = watches.begin(); iter != watches.end();) {
            if (std::find(roots.begin(), roots.end(), iter->first) == roots.end()) {
                closeStream(iter->second);
                iter = watches.erase(iter);
            } else {
                ++iter;
            }
        }

        bool hasStream = false;
        for (const auto& root : roots) {
            const auto [entry, inserted] = watches.try_emplace(root, Watch{this, root, {}});
            auto& watch = entry->second;
            if (inserted && !firstPass) watch.needsRescan = true;

            struct stat info {};
            const bool available = stat(root.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
            if (watch.invalidated || !available ||
                (watch.stream && (watch.device != info.st_dev || watch.inode != info.st_ino))) {
                closeStream(watch);
                watch.invalidated = false;
                watch.needsRescan = true;
            }
            if (!available) continue;

            if (!watch.stream) {
                std::error_code error;
                watch.nativeRoot = std::filesystem::canonical(root, error).string();
                if (error) {
                    watch.needsRescan = true;
                    continue;
                }
                const auto cfPath = CFStringCreateWithCString(
                    kCFAllocatorDefault, watch.nativeRoot.c_str(), kCFStringEncodingUTF8);
                if (!cfPath) continue;
                const void* value = cfPath;
                const auto paths = CFArrayCreate(kCFAllocatorDefault, &value, 1, &kCFTypeArrayCallBacks);
                FSEventStreamContext context = {};
                context.info = &watch;
                const auto stream = paths ? FSEventStreamCreate(
                    kCFAllocatorDefault, callback, &context, paths,
                    kFSEventStreamEventIdSinceNow, 0.15,
                    kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer |
                    kFSEventStreamCreateFlagWatchRoot) : nullptr;
                if (paths) CFRelease(paths);
                CFRelease(cfPath);
                if (stream) {
                    FSEventStreamScheduleWithRunLoop(stream, loop, kCFRunLoopDefaultMode);
                    if (FSEventStreamStart(stream)) {
                        watch.stream = stream;
                        watch.device = info.st_dev;
                        watch.inode = info.st_ino;
                    } else {
                        FSEventStreamInvalidate(stream);
                        FSEventStreamRelease(stream);
                    }
                }
                if (!watch.stream) {
                    watch.needsRescan = true;
                    continue;
                }
                if (watch.needsRescan && m_running.load()) {
                    watch.needsRescan = false;
                    coalesceAndEmit({EventType::NeedRescan, root, {}, true});
                }
            }
            hasStream = true;
        }
        firstPass = false;
        if (hasStream) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
        } else {
            std::unique_lock<std::mutex> lock(m_macWatchesMutex);
            m_macWatchesChanged.wait_for(lock, std::chrono::milliseconds(500), [&] {
                return !m_running.load() || roots != m_macWatchPaths;
            });
        }
        flushCoalescedEvents();
    }
    for (auto& entry : watches) closeStream(entry.second);
    std::lock_guard<std::mutex> lock(m_coalesceMutex);
    m_pendingModified.clear();
}

#endif // __APPLE__
