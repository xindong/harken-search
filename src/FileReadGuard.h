#pragma once

// Keeps one unreadable audio file from holding up the work around it.
//
// Two things go wrong on a failing disk. A read comes back with an error that
// the decoders below us report as "end of file", so callers keep asking the
// same bad file for more. Or the read does not come back at all: the operating
// system is still retrying, and nothing can interrupt the thread inside it.
//
// Run() therefore does the reading on a helper thread. The first read error
// ends the file. The caller stops waiting as soon as it is cancelled, or when
// the file has delivered nothing for a long time; the helper is then left
// behind, owns everything it touches, and ends when its read returns.
//
// Slow is not broken: every completed read restarts the clock, and only the
// longest-waiting file on a disk is ever judged, because one bad sector makes
// every other read on that disk wait too.

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace HarkenSearch::FileReadGuard {

// Failure codes stored with a file and turned into the scan's failure list.
inline constexpr const char* kReadFailedCode = "read_failed";
inline constexpr const char* kReadStalledCode = "read_stalled";

// Longer than an external disk needs to spin up, even with other reads queued.
inline constexpr std::chrono::milliseconds kStallLimit{60000};

struct Session {
    explicit Session(std::string filePath) : path(std::move(filePath)) {}
    const std::string path;
    std::atomic<bool> stop{false};
    std::atomic<bool> failed{false};
    std::atomic<std::uint64_t> progress{0};
};

inline Session*& CurrentSession() {
    static thread_local Session* session = nullptr;
    return session;
}

// The file being read on this thread already hit a read error.
inline bool ReadFailed() {
    const Session* session = CurrentSession();
    return session && session->failed.load(std::memory_order_acquire);
}

inline void NoteProgress() {
    if (Session* session = CurrentSession())
        session->progress.fetch_add(1, std::memory_order_acq_rel);
}

inline void NoteReadError() {
    if (Session* session = CurrentSession())
        session->failed.store(true, std::memory_order_release);
}

#ifdef HARKEN_FILE_READ_TEST_HOOKS
// Called before every guarded read. Returning true makes that read fail the
// way a bad sector does; blocking makes it hang.
inline std::function<bool(const std::string& path)> g_testReadHook;
inline std::atomic<std::int64_t> g_testStallLimitMs{0};
#endif

// fread for decoders. Outside Run() it is plain fread.
inline std::size_t Read(void* destination, std::size_t size, std::size_t count, std::FILE* file) {
    Session* session = CurrentSession();
    if (!session) return std::fread(destination, size, count, file);
    if (session->stop.load(std::memory_order_acquire) ||
        session->failed.load(std::memory_order_acquire))
        return 0;
#ifdef HARKEN_FILE_READ_TEST_HOOKS
    if (g_testReadHook && g_testReadHook(session->path)) {
        NoteReadError();
        return 0;
    }
#endif
    const std::size_t got = std::fread(destination, size, count, file);
    if (got < count && std::ferror(file)) NoteReadError();
    else NoteProgress();
    return got;
}

// ferror that also covers the reads refused above. A decoder that saw neither
// an error nor the end of the file would keep asking forever.
inline int Error(std::FILE* file) {
    const Session* session = CurrentSession();
    if (session && (session->failed.load(std::memory_order_acquire) ||
                    session->stop.load(std::memory_order_acquire)))
        return EIO;
    return std::ferror(file);
}

inline int ReadByte(std::FILE* file) {
    if (!CurrentSession()) return std::fgetc(file);
    unsigned char value = 0;
    return Read(&value, 1, 1, file) == 1 ? value : EOF;
}

enum class Outcome { Completed, Cancelled, Stalled };

namespace Detail {

// The disk a path lives on, read off its spelling: asking the system could hang.
inline std::string VolumeOf(const std::string& path) {
    const auto through = [&](std::size_t start) {
        const auto end = path.find_first_of("/\\", start);
        return path.substr(0, end);
    };
    if (path.size() > 1 && path[1] == ':') return path.substr(0, 2);
    if (path.rfind("/Volumes/", 0) == 0) return through(9);
    if (path.rfind("\\\\", 0) == 0) return through((std::min)(through(2).size() + 1, path.size()));
    return "/";
}

#ifdef HARKEN_FILE_READ_TEST_HOOKS
inline std::atomic<int> g_testAbandonedReads{0};
#endif

// Everyone waiting on one disk, in the order they last made progress, plus the
// files given up as stalled whose read has still not returned.
class Waiting {
public:
    explicit Waiting(const std::string& path) : path_(path), volume_(VolumeOf(path)) { Refresh(); }
    ~Waiting() {
        std::lock_guard<std::mutex> lock(All().mutex);
        All().volumes[volume_].order.erase(ticket_);
    }
    Waiting(const Waiting&) = delete;
    Waiting& operator=(const Waiting&) = delete;

    void Refresh() {
        auto& all = All();
        std::lock_guard<std::mutex> lock(all.mutex);
        auto& order = all.volumes[volume_].order;
        order.erase(ticket_);
        ticket_ = ++all.next;
        order.insert(ticket_);
    }
    bool WaitedLongest() const {
        auto& all = All();
        std::lock_guard<std::mutex> lock(all.mutex);
        return *all.volumes[volume_].order.begin() == ticket_;
    }
    bool FileIsHanging() const { return FileIsHanging(path_); }

    static bool FileIsHanging(const std::string& path) {
        auto& all = All();
        std::lock_guard<std::mutex> lock(all.mutex);
        const auto volume = all.volumes.find(VolumeOf(path));
        return volume != all.volumes.end() && volume->second.hanging.count(path) != 0;
    }
    static void MarkHanging(const std::string& path) {
        std::lock_guard<std::mutex> lock(All().mutex);
        All().volumes[VolumeOf(path)].hanging.insert(path);
    }
    static void ReadReturned(const std::string& path) {
        std::lock_guard<std::mutex> lock(All().mutex);
        auto& hanging = All().volumes[VolumeOf(path)].hanging;
        const auto found = hanging.find(path);
        if (found != hanging.end()) hanging.erase(found);
    }

    std::chrono::milliseconds Limit() const {
#ifdef HARKEN_FILE_READ_TEST_HOOKS
        if (const auto overrideMs = g_testStallLimitMs.load(); overrideMs > 0)
            return std::chrono::milliseconds(overrideMs);
#endif
        // This many files hanging on one disk means the disk is gone, not slow.
        constexpr std::size_t kDeadDiskFiles = 8;
        auto& all = All();
        std::lock_guard<std::mutex> lock(all.mutex);
        return all.volumes[volume_].hanging.size() >= kDeadDiskFiles
            ? std::chrono::milliseconds(5000) : kStallLimit;
    }

private:
    struct Volume {
        std::set<std::uint64_t> order;
        std::multiset<std::string> hanging;
    };
    struct Registry {
        std::mutex mutex;
        std::map<std::string, Volume> volumes;
        std::uint64_t next = 0;
    };
    static Registry& All() {
        static Registry* registry = new Registry;  // a left-behind read may end during exit
        return *registry;
    }
    const std::string path_;
    const std::string volume_;
    std::uint64_t ticket_ = 0;
};

}  // namespace Detail

// Runs work(state, stop) and waits for it. The work must keep everything it
// uses inside `state`: after Cancelled or Stalled it may still be running, and
// the caller must not read `state`. readFailed reports a read error seen during
// a completed run. Exceptions thrown by the work are rethrown here.
template <typename State>
Outcome Run(const std::string& path,
            const std::function<bool()>& cancelled,
            const std::shared_ptr<State>& state,
            std::function<void(State&, const std::atomic<bool>&)> work,
            bool* readFailed = nullptr) {
    if (readFailed) *readFailed = false;
    if (Session* outer = CurrentSession()) {
        work(*state, outer->stop);
        if (readFailed) *readFailed = ReadFailed();
        return Outcome::Completed;
    }
    if (cancelled && cancelled()) return Outcome::Cancelled;
    // Already given up, and its read has not come back: do not hang another thread.
    if (Detail::Waiting::FileIsHanging(path)) return Outcome::Stalled;

    struct Job {
        explicit Job(const std::string& filePath) : session(filePath) {}
        Session session;
        std::mutex mutex;
        std::condition_variable finished;
        bool done = false;
        bool stalled = false;
        bool abandoned = false;
        std::exception_ptr error;
    };
    auto job = std::make_shared<Job>(path);
    auto body = [job, state, work = std::move(work)]() {
        CurrentSession() = &job->session;
        std::exception_ptr error;
        try {
            work(*state, job->session.stop);
        } catch (...) {
            error = std::current_exception();
        }
        CurrentSession() = nullptr;
        {
            std::lock_guard<std::mutex> lock(job->mutex);
            job->error = error;
            job->done = true;
            if (job->stalled) Detail::Waiting::ReadReturned(job->session.path);
#ifdef HARKEN_FILE_READ_TEST_HOOKS
            if (job->abandoned) --Detail::g_testAbandonedReads;
#endif
        }
        job->finished.notify_all();
    };
    std::thread helper;
    try {
        helper = std::thread(body);
    } catch (const std::system_error&) {
        body();  // no thread to spare: read here, without the ability to leave
    }

    const auto abandon = [&](Outcome outcome) {
        job->abandoned = true;
#ifdef HARKEN_FILE_READ_TEST_HOOKS
        ++Detail::g_testAbandonedReads;
#endif
        if (outcome == Outcome::Stalled) {
            job->stalled = true;
            Detail::Waiting::MarkHanging(path);
        }
        helper.detach();
        return outcome;
    };

    Detail::Waiting waiting(path);
    std::unique_lock<std::mutex> lock(job->mutex);
    const auto isDone = [&] { return job->done; };
    std::uint64_t seenProgress = 0;
    std::chrono::milliseconds quiet{0};
    auto lastTick = std::chrono::steady_clock::now();
    while (!job->finished.wait_for(lock, std::chrono::milliseconds(50), isDone)) {
        const auto now = std::chrono::steady_clock::now();
        // A sleeping computer is not a stalled disk: one tick never counts for more.
        const auto tick = (std::min)(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick),
            std::chrono::milliseconds(250));
        lastTick = now;

        if (cancelled && cancelled()) {
            job->session.stop.store(true, std::memory_order_release);
            // A healthy read ends within one block; let it close the file.
            if (job->finished.wait_for(lock, std::chrono::milliseconds(200), isDone)) break;
            return abandon(Outcome::Cancelled);
        }
        const auto progress = job->session.progress.load(std::memory_order_acquire);
        if (progress != seenProgress) {
            seenProgress = progress;
            quiet = std::chrono::milliseconds(0);
            waiting.Refresh();
            continue;
        }
        // Another step already gave this file up; waiting again would double the delay.
        const bool givenUp = waiting.FileIsHanging();
        if (!givenUp && !waiting.WaitedLongest()) continue;
        quiet += tick;
        if (givenUp || quiet >= waiting.Limit()) {
            job->session.stop.store(true, std::memory_order_release);
            return abandon(Outcome::Stalled);
        }
    }
    lock.unlock();
    if (helper.joinable()) helper.join();
    if (job->error) std::rethrow_exception(job->error);
    if (readFailed) *readFailed = job->session.failed.load(std::memory_order_acquire);
    return Outcome::Completed;
}

inline std::function<bool()> CancelledBy(const std::atomic<bool>* flag) {
    return [flag] { return flag && flag->load(std::memory_order_acquire); };
}

}  // namespace HarkenSearch::FileReadGuard
