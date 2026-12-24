#include "bronze_host/host_repeatable.h"

#include "embed/embed_repeatable.h"

#include <atomic>

namespace bro::bronze_host {

namespace {
std::atomic<bool> g_seeded{false};
std::atomic<uint64_t> g_seed{0};
std::atomic<double> g_dateStart{0.0};
std::atomic<double> g_clockMs{0.0};
}  // namespace

void seedRun(uint64_t seed) {
    g_seed.store(seed);
    g_seeded.store(true);
    bronze::embed::setRandomSeed(seed);
}

void seedWorker(uint64_t number) {
    if (g_seeded.load()) bronze::embed::setRandomSeed(g_seed.load() ^ (number + 1) * 0xD6E8FEB86659FD93ull);
}

void startDateAt(double ms) {
    g_dateStart.store(ms);
    bronze::embed::setWallClock([] { return g_dateStart.load(std::memory_order_relaxed) + g_clockMs.load(std::memory_order_relaxed); });
}

void noteRunClock(double clockMs) { g_clockMs.store(clockMs, std::memory_order_relaxed); }

}  // namespace bro::bronze_host
