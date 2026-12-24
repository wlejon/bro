#pragma once

// Threads kept together for many short jobs one after another (a Fanout wakes its threads
// for each run, which costs more than some jobs take). lead() runs once, on whichever
// thread; the others stay with it, watching for work, until it returns. Within it run()
// does one job over n lots at once; lots go to whoever is free, so a thread that comes
// late or not at all holds nothing up.

#include "dynamics/fanout.h"

#include <atomic>
#include <cstdint>
#include <thread>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace bro::dynamics {

class Team {
public:
    template <class Lead>
    void with(Fanout& threads, int count, const Lead& lead) {
        if (count < 2) { lead(); return; }
        over_.store(false, std::memory_order_relaxed);
        many_ = true;
        threads.run(static_cast<std::size_t>(count), [&](std::size_t i) {
            if (i == 0) {
                lead();
                over_.store(true, std::memory_order_release);
            } else {
                for (int idle = 0; !over_.load(std::memory_order_acquire);) {
                    if (take()) idle = 0;
                    else if (++idle < 4000) rest();
                    else std::this_thread::yield();
                }
            }
        });
        many_ = false;
    }

    // job(i) for each i in [0, n), at once; from within lead() alone.
    template <class Job>
    void run(std::size_t n, const Job& job) {
        if (!many_ || n < 2 || n > kMost) {
            for (std::size_t i = 0; i < n; i++) job(i);
            return;
        }
        job_ = &job;
        call_ = [](const void* j, std::size_t i) { (*static_cast<const Job*>(j))(i); };
        left_.store(n, std::memory_order_relaxed);
        round_++;
        next_.store(round_ << 40 | static_cast<std::uint64_t>(n) << 20, std::memory_order_release);
        while (take()) {}
        while (left_.load(std::memory_order_acquire) != 0) rest();
    }

private:
    // The round, how many lots it has, and the next of them, in one: whoever gets a lot of a
    // round holds that round open until it is done, so the job it reads is that round's.
    static constexpr std::uint64_t kMost = (1u << 20) - 4096;
    bool take() {
        const auto open = [](std::uint64_t v) { return (v & 0xfffff) < (v >> 20 & 0xfffff); };
        if (!open(next_.load(std::memory_order_relaxed))) return false;
        const std::uint64_t got = next_.fetch_add(1, std::memory_order_acquire);
        if (!open(got)) return false;
        call_(job_, static_cast<std::size_t>(got & 0xfffff));
        left_.fetch_sub(1, std::memory_order_release);
        return true;
    }
    static void rest() {
#if defined(__x86_64__) || defined(_M_X64)
        _mm_pause();
#elif defined(__aarch64__) && !defined(_MSC_VER)
        __asm__ __volatile__("yield");
#else
        std::this_thread::yield();
#endif
    }

    alignas(64) std::atomic<std::uint64_t> next_{0};
    alignas(64) std::atomic<std::uint64_t> left_{0};
    alignas(64) std::atomic<bool> over_{true};
    const void* job_ = nullptr;
    void (*call_)(const void*, std::size_t) = nullptr;
    std::uint64_t round_ = 0;
    bool many_ = false;
};

}  // namespace bro::dynamics
