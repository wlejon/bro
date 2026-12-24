#include "util/parallel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace bro::util {

namespace {

// Its threads sleep between runs and are never joined: the process ends with
// them asleep, and the pool itself is never destroyed.
class Helpers {
public:
    Helpers() {
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        count_ = std::clamp(cores / 2, 2u, 12u) - 1;
        for (unsigned k = 0; k < count_; ++k) std::thread([this, k] { loop(k); }).detach();
    }

    void run(size_t n, size_t atOnce, const std::function<void(size_t)>& fn) {
        std::unique_lock<std::mutex> only(running_, std::try_to_lock);
        const size_t shares = (n + atOnce - 1) / atOnce;
        if (!only || shares < 2) {
            for (size_t k = 0; k < n; ++k) fn(k);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            fn_ = &fn;
            n_ = n;
            atOnce_ = atOnce;
            next_.store(0, std::memory_order_relaxed);
            wanted_ = static_cast<unsigned>(std::min<size_t>(shares - 1, count_));
            busy_ = wanted_;
            ++turn_;
        }
        wake_.notify_all();
        work(fn, n, atOnce);
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [this] { return busy_ == 0; });
        fn_ = nullptr;
    }

private:
    void work(const std::function<void(size_t)>& fn, size_t n, size_t atOnce) {
        for (;;) {
            const size_t from = next_.fetch_add(atOnce, std::memory_order_relaxed);
            if (from >= n) return;
            for (size_t k = from; k < std::min(n, from + atOnce); ++k) fn(k);
        }
    }
    void loop(unsigned me) {
        uint64_t seen = 0;
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return turn_ != seen; });
            seen = turn_;
            if (me >= wanted_ || !fn_) continue;
            const auto& fn = *fn_;
            const size_t n = n_, atOnce = atOnce_;
            lock.unlock();
            work(fn, n, atOnce);
            lock.lock();
            if (--busy_ == 0) done_.notify_one();
        }
    }

    unsigned count_ = 0;
    std::mutex running_;   // held by the run under way
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    const std::function<void(size_t)>* fn_ = nullptr;
    size_t n_ = 0, atOnce_ = 1;
    std::atomic<size_t> next_{0};
    unsigned wanted_ = 0, busy_ = 0;
    uint64_t turn_ = 0;
};

} // namespace

void parallelFor(size_t n, size_t atOnce, const std::function<void(size_t)>& fn) {
    if (n == 0) return;
    static Helpers& helpers = *new Helpers;
    helpers.run(n, std::max<size_t>(1, atOnce), fn);
}

} // namespace bro::util
