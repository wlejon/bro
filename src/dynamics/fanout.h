#pragma once

// A few threads of a world's own that run one job over n items at once (each item once,
// whichever thread is free takes the next), for the structures' work that touches only the
// structure it is for. The caller's thread takes items too, and run() returns once all are
// done. Kept waiting between runs: a run costs a wake, not a thread.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace bro::dynamics {

class Fanout {
public:
    explicit Fanout(int threads) {
        for (int i = 0; i < std::max(0, threads); i++) pool_.emplace_back([this] { work(); });
    }
    ~Fanout() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            quit_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : pool_) t.join();
    }
    Fanout(const Fanout&) = delete;
    Fanout& operator=(const Fanout&) = delete;

    // job(i) for each i in [0, n), at once.
    void run(std::size_t n, const std::function<void(std::size_t)>& job) {
        if (n == 0) return;
        if (n == 1 || pool_.empty()) {
            for (std::size_t i = 0; i < n; i++) job(i);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            job_ = &job;
            n_ = n;
            next_.store(0, std::memory_order_relaxed);
            left_ = n;
            round_++;
        }
        wake_.notify_all();
        take(job, n);
        // (Every thread out of the round, not only every item done: one still taking its
        // last turn of the counter would otherwise take the next round's first item.)
        std::unique_lock<std::mutex> lock(mu_);
        done_.wait(lock, [this] { return left_ == 0 && in_ == 0; });
        job_ = nullptr;
    }

private:
    void take(const std::function<void(std::size_t)>& job, std::size_t n) {
        std::size_t did = 0;
        for (std::size_t i; (i = next_.fetch_add(1, std::memory_order_relaxed)) < n;) {
            job(i);
            did++;
        }
        if (did == 0) return;
        std::lock_guard<std::mutex> lock(mu_);
        left_ -= did;
        if (left_ == 0) done_.notify_all();
    }
    void work() {
        std::uint64_t seen = 0;
        for (;;) {
            const std::function<void(std::size_t)>* job;
            std::size_t n;
            {
                std::unique_lock<std::mutex> lock(mu_);
                wake_.wait(lock, [&] { return quit_ || (round_ != seen && job_); });
                if (quit_) return;
                seen = round_;
                job = job_;
                n = n_;
                in_++;
            }
            take(*job, n);
            std::lock_guard<std::mutex> lock(mu_);
            in_--;
            if (in_ == 0) done_.notify_all();
        }
    }

    std::vector<std::thread> pool_;
    std::mutex mu_;
    std::condition_variable wake_, done_;
    const std::function<void(std::size_t)>* job_ = nullptr;
    std::size_t n_ = 0, left_ = 0, in_ = 0;
    std::atomic<std::size_t> next_{0};
    std::uint64_t round_ = 0;
    bool quit_ = false;
};

}  // namespace bro::dynamics
