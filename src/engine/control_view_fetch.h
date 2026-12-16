#pragma once

// ---------------------------------------------------------------------------
// Asking another bro (an app's endpoint), off the engine thread
// ---------------------------------------------------------------------------

#include "engine/control.h"

#include <brolink/stream.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace bro::engine::control_view {

struct Fetch {
    std::mutex mu;
    std::unique_ptr<brolink::Stream> stream;
    bool cancelled = false;
    std::atomic<bool> done{false};
    bool ok = false;
    std::string payload;
    int window = 0;

    std::pair<bool, std::string> result() {
        std::lock_guard<std::mutex> lk(mu);
        if (!done.load(std::memory_order_acquire)) {
            return {false, payload.empty() ? std::string("timed out") : payload};
        }
        return {ok, payload};
    }
};
using FetchPtr = std::shared_ptr<Fetch>;

FetchPtr startFetch(const std::string& endpoint, std::vector<std::string> argv, int window);
void cancelFetch(Fetch& f);

// Calls `then` on the engine thread once every fetch has answered, or at
// `timeoutMs` (the rest cancelled, reading as failed).
void whenAll(ControlServer& s, std::vector<FetchPtr> fetches, double timeoutMs, std::function<void()> then);

}  // namespace bro::engine::control_view
