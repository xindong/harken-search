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
// longest-waiting file is ever judged, because one bad sector makes every
// other read on that disk wait too.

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
// Tag parsing reports no progress of its own, so the whole parse gets this.
inline constexpr std::chrono::milliseconds kTagStallLimit{180000};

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

inline std::atomic<int>& AbandonedReads() {
    static std::atomic<int> count{0};
    return count;
}

// Files in the order they last made progress; the front one has waited longest.
class WaitOrder {
public:
    WaitOrder() { Refresh(); }
    ~WaitOrder() {
        std::lock_guard<std::mutex> lock(Shared().mutex);
        Shared().waiting.erase(ticket_);
    }
    WaitOrder(const WaitOrder&) = delete;
    WaitOrder& operator=(const WaitOrder&) = delete;

    void Refresh() {
        auto& shared = Shared();
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.waiting.erase(ticket_);
        ticket_ = ++shared.next;
        shared.waiting.insert(ticket_);
    }
    bool WaitedLongest() const {
        auto& shared = Shared();
        std::lock_guard<std::mutex> lock(shared.mutex);
        return *shared.waiting.begin() == ticket_;
    }

private:
    struct State {
        std::mutex mutex;
        std::set<std::uint64_t> waiting;
        std::uint64_t next = 0;
    };
    static State& Shared() {
        static State* state = new State;  // outlives workers joined during exit
        return *state;
    }
    std::uint64_t ticket_ = 0;
};

inline std::chrono::milliseconds EffectiveLimit(std::chrono::milliseconds limit) {
#ifdef HARKEN_FILE_READ_TEST_HOOKS
    if (const auto overrideMs = g_testStallLimitMs.load(); overrideMs > 0)
        limit = std::chrono::milliseconds(overrideMs);
#endif
    // This many reads still hanging means the device is gone, not slow. Files
    // elsewhere still pass, because any completed read restarts their clock.
    constexpr int kDeadDeviceReads = 8;
    if (AbandonedReads().load(std::memory_order_acquire) >= kDeadDeviceReads)
        limit = (std::min)(limit, std::chrono::milliseconds(5000));
    return limit;
}

}  // namespace Detail

// Runs work(state, stop) and waits for it. The work must keep everything it
// uses inside `state`: after Cancelled or Stalled it may still be running, and
// the caller must not read `state`. readFailed reports a read error seen during
// a completed run. Exceptions thrown by the work are rethrown here.
template <typename State>
Outcome Run(const std::string& path,
            const std::function<bool()>& cancelled,
            std::chrono::milliseconds stallLimit,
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

    struct Job {
        explicit Job(const std::string& filePath) : session(filePath) {}
        Session session;
        std::mutex mutex;
        std::condition_variable finished;
        bool done = false;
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
            if (job->abandoned)
                Detail::AbandonedReads().fetch_sub(1, std::memory_order_acq_rel);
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
        Detail::AbandonedReads().fetch_add(1, std::memory_order_acq_rel);
        helper.detach();
        return outcome;
    };

    Detail::WaitOrder order;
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
            order.Refresh();
            continue;
        }
        if (!order.WaitedLongest()) continue;
        quiet += tick;
        if (quiet >= Detail::EffectiveLimit(stallLimit)) {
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
