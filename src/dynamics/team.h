#pragma once

// Threads kept together for many short jobs one after another (a Fanout wakes its threads
// for each run, which costs more than some jobs take). lead() runs once, on whichever
// thread; the others stay with it, watching for work, until it returns. Within it run()
// does one job over n lots at once; lots go to whoever is free, so a thread that comes
// late or not at all holds nothing up.

#include "dynamics/fanout.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <thread>
#include <vector>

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
        count_ = count;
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

    // What takes many steps in a fixed order, cut into parts: job(part, step) for each step in
    // [0, steps) of each part, no part a step ahead of one it meets (meets[part], a bit for each
    // other; both ways). Only those wait for each other, not all for all at each step.
    template <class Job>
    void steps(const std::vector<std::uint64_t>& meets, std::uint32_t steps, const Job& job) {
        const std::size_t parts = meets.size();
        if (!many_) {
            for (std::uint32_t s = 0; s < steps; s++) for (std::size_t p = 0; p < parts; p++) job(p, s);
            return;
        }
        for (std::size_t p = 0; p < parts; p++) done_[p].twice.store(0, std::memory_order_relaxed);
        // One step of a part, if it is no one's now and may go on.
        const auto step = [&](std::size_t p) {
            std::uint32_t at = done_[p].twice.load(std::memory_order_acquire);
            if (at & 1 || at >= 2 * steps) return false;
            for (std::uint64_t m = meets[p]; m; m &= m - 1)
                if ((done_[static_cast<std::size_t>(std::countr_zero(m))].twice.load(std::memory_order_acquire) | 1) < at) return false;
            if (!done_[p].twice.compare_exchange_strong(at, at + 1, std::memory_order_acquire)) return false;
            job(p, at / 2);
            done_[p].twice.store(at + 2, std::memory_order_release);
            return true;
        };
        const auto threads = std::min(static_cast<std::size_t>(count_), parts);
        run(threads, [&](std::size_t who) {
            const std::size_t from = parts * who / threads, to = parts * (who + 1) / threads;
            for (int idle = 0;;) {
                bool any = false, all = true;
                for (std::size_t p = from; p < to; p++) while (step(p)) any = true;
                // (Another's only when its own have waited a while: it would come into the wrong cache.)
                if (!any && idle > kPatience) for (std::size_t p = 0; p < parts && !any; p++) any = step(p);
                if (any) { idle = 0; continue; }
                for (std::size_t p = 0; p < parts && all; p++) all = done_[p].twice.load(std::memory_order_acquire) >= 2 * steps;
                if (all) return;
                if (++idle < 4000) rest();
                else std::this_thread::yield();
            }
        });
    }
    static constexpr std::size_t kParts = 64;   // at most

private:
    static constexpr int kPatience = 30;
    struct alignas(64) Done { std::atomic<std::uint32_t> twice{0}; };   // steps done, twice over, and one while one is being done
    Done done_[kParts];
    int count_ = 1;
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
