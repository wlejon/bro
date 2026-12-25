#include "util/load_timing.h"

#include "util/time.h"

#include <atomic>
#include <mutex>
#include <utility>

namespace bro::util {

namespace {

constexpr size_t kKept = 500;

struct Finished {
    std::mutex mu;
    std::vector<LoadTiming> loads;
    std::atomic<bool> any{false};
};

// Never destroyed: a decode thread may finish a load as the process exits.
Finished& finished() {
    static auto* f = new Finished();
    return *f;
}

}  // namespace

LoadTimer::LoadTimer(const std::string& source, ResourceKind kind) {
    timing_.source = source;
    timing_.kind = kind;
    timing_.startMs = currentTimeMs();
}

LoadTimer::~LoadTimer() {
    timing_.endMs = currentTimeMs();
    Finished& f = finished();
    const std::lock_guard lock(f.mu);
    if (f.loads.size() >= kKept) return;
    f.loads.push_back(std::move(timing_));
    f.any.store(true, std::memory_order_release);
}

std::vector<LoadTiming> takeLoadTimings() {
    Finished& f = finished();
    if (!f.any.load(std::memory_order_acquire)) return {};
    const std::lock_guard lock(f.mu);
    f.any.store(false, std::memory_order_release);
    return std::exchange(f.loads, {});
}

}  // namespace bro::util
