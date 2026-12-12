#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace bro::render {

/// Tiny coordination primitive shared between the main thread and a single
/// worker thread that produces a frame's layers. The worker draws into the
/// back buffer and publishes it; the main thread claims the result before
/// compositing it.
///
/// The state machine is intentionally tiny:
///
///     Idle ──postRequest()──▶ Requested
///     Requested ──worker waitForRequest()──▶ (worker proceeds) ──markBusy()──▶ Busy
///     Busy ──publishResult()──▶ ResultReady
///     ResultReady ──main tryClaimResult()──▶ Idle
///
/// Either side may issue postShutdown() at any time; the worker's
/// waitForRequest() returns false in that case, and publishResult() does
/// not publish.
class FrameWorker {
public:
    enum State : uint32_t {
        Idle        = 0,
        Requested   = 1,
        Busy        = 2,
        ResultReady = 3,
        Shutdown    = 4,
    };

    // ---- main thread ----

    /// Idle → Requested. No-op if not Idle (caller must check isIdle()).
    void postRequest() {
        uint32_t expected = Idle;
        if (state_.compare_exchange_strong(expected, Requested,
                                           std::memory_order_release,
                                           std::memory_order_relaxed)) {
            state_.notify_one();
        }
    }

    /// Any state → Shutdown. Safe to call once; subsequent calls are no-ops
    /// because waitForRequest treats Shutdown as terminal.
    void postShutdown() {
        state_.store(Shutdown, std::memory_order_release);
        state_.notify_one();
        wakeTimedWaiter();
    }

    /// If the worker has published a result, transition back to Idle.
    /// Returns true iff a result was claimed.
    bool tryClaimResult() {
        uint32_t expected = ResultReady;
        if (state_.compare_exchange_strong(expected, Idle,
                                           std::memory_order_release,
                                           std::memory_order_relaxed)) {
            state_.notify_one();
            return true;
        }
        return false;
    }

    /// Block until the worker is Idle. Used at shutdown / before destructive
    /// operations (e.g. resizing pools) where we need a quiescent worker.
    /// Drops a published result on the way through.
    ///
    /// Shutdown counts as quiescent and returns. It is terminal — nothing ever
    /// moves the state out of it — so waiting for Idle from there would block
    /// forever. Either side may postShutdown() at any time, including while
    /// this call is parked on the wait below, so the check has to be inside the
    /// loop, not just at the top.
    void waitUntilIdle() {
        for (;;) {
            uint32_t s = state_.load(std::memory_order_acquire);
            if (s == Idle || s == Shutdown) return;
            if (s == ResultReady) {
                tryClaimResult();
                return;
            }
            // Requested or Busy — wait for any transition.
            state_.wait(s, std::memory_order_acquire);
        }
    }

    bool isIdle() const {
        return state_.load(std::memory_order_acquire) == Idle;
    }

    bool isResultReady() const {
        return state_.load(std::memory_order_acquire) == ResultReady;
    }

    bool isBusyOrRequested() const {
        uint32_t s = state_.load(std::memory_order_acquire);
        return s == Requested || s == Busy;
    }

    /// Wait up to `timeoutMs` for the request in flight to publish. True
    /// once a result is ready; false at the timeout, or at once when nothing
    /// is in flight. std::atomic::wait has no timeout, so this parks on a
    /// condition variable the publish wakes: the frame goes on the moment the
    /// raster is done. (It polled with a 100 us sleep, which Windows rounds up
    /// to a timer tick: a frame waiting on its raster lost up to a
    /// millisecond after the raster finished.)
    bool waitForResult(double timeoutMs) {
        const auto until = std::chrono::steady_clock::now() +
                           std::chrono::microseconds(static_cast<int64_t>(timeoutMs * 1000.0));
        std::unique_lock<std::mutex> lock(waitMutex_);
        for (;;) {
            const uint32_t s = state_.load(std::memory_order_acquire);
            if (s == ResultReady) return true;
            if (s != Requested && s != Busy) return false;
            if (waitCv_.wait_until(lock, until) == std::cv_status::timeout)
                return state_.load(std::memory_order_acquire) == ResultReady;
        }
    }

    State stateForDebug() const {
        return static_cast<State>(state_.load(std::memory_order_acquire));
    }

    // ---- worker thread ----

    /// Block until either a request arrives or shutdown is signaled.
    /// Returns false on shutdown (worker should exit its loop).
    bool waitForRequest() {
        for (;;) {
            uint32_t s = state_.load(std::memory_order_acquire);
            if (s == Shutdown) return false;
            if (s == Requested) return true;
            state_.wait(s, std::memory_order_acquire);
        }
    }

    /// Requested → Busy. Worker calls this once it has captured the snapshot
    /// and is about to start drawing. Allows the main thread's isBusyOrRequested()
    /// check to differentiate "queued" from "actively running".
    void markBusy() {
        state_.store(Busy, std::memory_order_release);
    }

    /// Busy → ResultReady, unless the main thread already issued shutdown.
    void publishResult() {
        uint32_t expected = Busy;
        if (state_.compare_exchange_strong(expected, ResultReady,
                                           std::memory_order_acq_rel,
                                           std::memory_order_acquire)) {
            state_.notify_one();
            wakeTimedWaiter();
        }
    }

private:
    /// Wakes a waitForResult(). The state is stored first; taking the mutex
    /// then means a waiter is either before its check (and sees the new
    /// state) or parked on the condition variable (and is notified).
    void wakeTimedWaiter() {
        { std::lock_guard<std::mutex> lock(waitMutex_); }
        waitCv_.notify_all();
    }

    std::atomic<uint32_t> state_{Idle};
    std::mutex waitMutex_;
    std::condition_variable waitCv_;
};

} // namespace bro::render
