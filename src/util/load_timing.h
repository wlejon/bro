#pragma once

// How long each of the page's loads took: what the resource entries of
// performance.getEntries() are made of (bronze_host/host_performance_entries.h).
// The loaders time themselves here from whatever thread they run on; the page's
// thread takes the finished ones once a frame.

#include "util/resource_interceptor.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::util {

struct LoadTiming {
    std::string source;  // the path or URL that was loaded
    ResourceKind kind = ResourceKind::Script;
    double startMs = 0.0;  // util::currentTimeMs
    double endMs = 0.0;
    uint64_t bytes = 0;    // 0: the load failed
};

/// Times one load, from its construction to its destruction.
class LoadTimer {
public:
    LoadTimer(const std::string& source, ResourceKind kind);
    ~LoadTimer();
    LoadTimer(const LoadTimer&) = delete;
    LoadTimer& operator=(const LoadTimer&) = delete;

    void loaded(uint64_t bytes) { timing_.bytes = bytes; }

private:
    LoadTiming timing_;
};

/// The loads finished since the last call, oldest first. Of loads nobody
/// takes, the first 500 are kept.
std::vector<LoadTiming> takeLoadTimings();

}  // namespace bro::util
