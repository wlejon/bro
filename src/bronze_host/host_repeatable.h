#pragma once

#include <cstdint>

namespace bro::bronze_host {

/// A run that can be had again (bro-headless --seed, --date).
///
/// Math.random of this thread starts from `seed`, and of a Worker from that
/// and the worker's number.
void seedRun(uint64_t seed);
/// On a worker's thread, before its script.
void seedWorker(uint64_t number);
/// Date starts at `ms` since 1970 and moves with the frame clock, as
/// performance.now() does.
void startDateAt(double ms);
/// The frame clock has moved.
void noteRunClock(double clockMs);

}  // namespace bro::bronze_host
