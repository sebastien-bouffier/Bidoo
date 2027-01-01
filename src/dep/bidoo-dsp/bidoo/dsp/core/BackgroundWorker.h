#pragma once

// A background worker thread and the lock-free hand-off of results back to the audio thread.
//
//  - BackgroundWorker runs `task` each time wake() is called and at least every pollMs (so a task
//    that polls an atomic request counter, as Peneque's FIR designer does, needs no wake()).
//    wake() sets an atomic flag and releases a semaphore: no lock, and a wake that lands just before
//    the worker goes to sleep is not lost (a condition variable notified without its mutex loses it,
//    and the task then waits a whole poll); the audio thread may call it. stop() (and the
//    destructor) waits for the task in progress to finish and joins: it never abandons or kills
//    the thread, whatever the machine load (a timeout there is what hangs a loaded test run).
//    The worker runs with denormals flushed (ScopedNoDenormals), as the audio callback and
//    ConvEngine's worker do: a new thread does not inherit that from the audio thread.
//  - LatestSlot<T> is the single-slot mailbox for results: the worker publish()es a heap object,
//    the audio thread take()s the newest one (wait-free). A result nobody took yet is deleted by
//    the publisher, on the worker thread. Hand the replaced object back through DeferredFree.
//
// Distilled from Peneque (EqEngine: design thread, pendingSet, retire fifo) and chourmo
// (Engine::pending / retired), and from ConvEngine's worker.

#include "Denormals.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <utility>
#include <version>

// A std::counting_semaphore where the standard library has it. Where it does not (an old macOS target:
// Peneque builds for 10.13), the wake falls back on a condition variable notified without its mutex,
// and a wake landing just before the worker sleeps waits for the next poll, as it always did. stop()
// (never on the audio thread) wakes under the mutex there, so its join never waits a poll (F-2058).
#if defined(__cpp_lib_semaphore) && ! defined(BIDOO_DSP_NO_SEMAPHORE)
 #include <semaphore>
 #define BIDOO_DSP_WORKER_SEMAPHORE 1
#else
 #include <condition_variable>
 #include <mutex>
 #define BIDOO_DSP_WORKER_SEMAPHORE 0
#endif

namespace bidoo::dsp
{
// Lowers the calling thread's priority below normal (Windows: THREAD_PRIORITY_BELOW_NORMAL, as
// Thread::Priority::low; macOS: the utility QoS class; Linux: nice +5). Nothing elsewhere.
void lowerCurrentThreadPriority() noexcept;

// Each variant has its own inline namespace: a file built with BIDOO_DSP_NO_SEMAPHORE (the suite's test of
// the fallback, F-2096) and one built without hold two different classes, never one class with two layouts.
#if BIDOO_DSP_WORKER_SEMAPHORE
inline namespace worker_semaphore
#else
inline namespace worker_condition
#endif
{
class BackgroundWorker
{
public:
    // low: below normal, for long background work (filter builds) that must not compete with the
    // editor and the host's other threads
    enum class Priority
    {
        normal,
        low
    };

    BackgroundWorker() = default;
    ~BackgroundWorker() { stop(); }

    BackgroundWorker (const BackgroundWorker&) = delete;
    BackgroundWorker& operator= (const BackgroundWorker&) = delete;

    // Not on the audio thread. Restarts when already running. The task runs once at start.
    void start (std::function<void()> newTask, int pollMs = 5, Priority priority = Priority::normal)
    {
        stop();
        task = std::move (newTask);
        poll = std::chrono::milliseconds (pollMs < 1 ? 1 : pollMs);
        quit.store (false, std::memory_order_relaxed);
        thread = std::thread (
            [this, priority]
            {
                if (priority == Priority::low)
                    lowerCurrentThreadPriority();
                loop();
            });
    }

    // Asks the task loop to end (the task can poll shouldExit()), waits for it and joins.
    void stop()
    {
        if (! thread.joinable())
            return;
        quit.store (true, std::memory_order_relaxed);
        signal.releaseLocked();
        thread.join();
        // back at rest for the next start(): nobody is left to take a token given now
        signal.drain();
        woken.store (false, std::memory_order_relaxed);
    }

    // Audio-thread safe: no lock. A flag, and a release only when no wake is pending yet (so
    // calling it often costs next to nothing).
    void wake() noexcept
    {
        if (! woken.exchange (true, std::memory_order_acq_rel))
            signal.release();
    }

    bool shouldExit() const noexcept { return quit.load (std::memory_order_relaxed); }
    bool isRunning() const noexcept { return thread.joinable(); }

private:
    // wake() releases only when it turns `woken` on, and only the worker turns it off, just before
    // running the task: a wake that finds it on releases nothing and needs nothing, the task has not
    // started yet. The worker takes every token after each wait (one it missed only means one more
    // run of the task), so at most two or three are ever pending, well within the semaphore's room.
#if BIDOO_DSP_WORKER_SEMAPHORE
    struct Signal
    {
        std::counting_semaphore<64> token { 0 };
        void release() noexcept { token.release(); }
        void releaseLocked() noexcept { token.release(); } // stop()'s wake: a token is never lost
        void waitFor (std::chrono::milliseconds time) { (void) token.try_acquire_for (time); }
        void drain() noexcept
        {
            while (token.try_acquire()) {}
        }
    };
#else
    struct Signal
    {
        std::mutex m;
        std::condition_variable cv;
        std::atomic<bool> token { false };
        void release() noexcept
        {
            token.store (true, std::memory_order_release);
            cv.notify_one();
        }
        // stop()'s wake, off the audio thread, so it may lock: under the mutex the token cannot land
        // between the worker's look at it and its sleep, where release()'s notify is lost and the join
        // would wait a whole poll (VocoderBank's designer polls every 250 ms)
        void releaseLocked()
        {
            {
                const std::lock_guard<std::mutex> g (m);
                token.store (true, std::memory_order_release);
            }
            cv.notify_one();
        }
        void waitFor (std::chrono::milliseconds time)
        {
            std::unique_lock<std::mutex> lock (m);
            cv.wait_for (lock, time, [this] { return token.load (std::memory_order_acquire); });
            token.store (false, std::memory_order_relaxed);
        }
        void drain() noexcept { token.store (false, std::memory_order_relaxed); }
    };
#endif

    void loop()
    {
        const ScopedNoDenormals noDenormals; // for the thread's whole life, as ConvEngine's worker
        while (! quit.load (std::memory_order_relaxed))
        {
            woken.store (false, std::memory_order_seq_cst);
            task();
            if (quit.load (std::memory_order_relaxed))
                break;
            signal.waitFor (poll);
            signal.drain();
        }
    }

    std::function<void()> task;
    std::chrono::milliseconds poll { 5 };
    std::thread thread;
    Signal signal;
    std::atomic<bool> quit { false }, woken { false };
};
} // inline namespace

template <typename T>
class LatestSlot
{
public:
    ~LatestSlot() { delete slot.exchange (nullptr, std::memory_order_acq_rel); }

    // Worker thread. Takes ownership; an older result nobody took is deleted here.
    void publish (T* result) noexcept { delete slot.exchange (result, std::memory_order_acq_rel); }

    // Audio thread. The newest result (ownership moves to the caller) or nullptr.
    T* take() noexcept
    {
        if (slot.load (std::memory_order_relaxed) == nullptr)
            return nullptr;
        return slot.exchange (nullptr, std::memory_order_acq_rel);
    }

    bool hasResult() const noexcept { return slot.load (std::memory_order_acquire) != nullptr; }

private:
    std::atomic<T*> slot { nullptr };
};
} // namespace bidoo::dsp
