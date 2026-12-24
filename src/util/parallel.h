#pragma once

// Many small independent jobs spread over the machine's cores.

#include <cstddef>
#include <functional>

namespace bro::util {

/// fn(0) ... fn(n - 1), each once, on this thread and on helpers; returns when
/// all are done. `atOnce` jobs are taken at a time: enough to be worth waking a
/// core for (some microseconds). Called while another thread's run is under
/// way, it does all of them on this thread.
void parallelFor(size_t n, size_t atOnce, const std::function<void(size_t)>& fn);

} // namespace bro::util
