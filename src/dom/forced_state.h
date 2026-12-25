#pragma once

// Pseudo-classes an element matches because a DevTools client says so (src/cdp,
// CSS.forcePseudoState), whatever the pointer and the focus do.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace bro::dom {

class Element;

enum ForcedState : uint8_t {
    kForcedHover = 1,
    kForcedActive = 2,
    kForcedFocus = 4,
    kForcedFocusWithin = 8,
    kForcedFocusVisible = 16,
    kForcedTarget = 32,
};

struct ForcedStates {
    /// How many elements have one: none, but for a client's sake, and then
    /// there is nothing to look up.
    std::atomic<int> count{0};
    std::mutex mu;
    struct Entry {
        uint64_t nodeId = 0;  // an element made where a freed one was is another
        uint8_t states = 0;
    };
    std::unordered_map<const Element*, Entry> of;
};
inline ForcedStates forcedStates;

/// Whether `el`, whose node id is `nodeId`, is made to match `state`.
inline bool isForced(const Element* el, uint64_t nodeId, ForcedState state) {
    if (forcedStates.count.load(std::memory_order_relaxed) == 0) return false;
    std::lock_guard<std::mutex> lock(forcedStates.mu);
    const auto it = forcedStates.of.find(el);
    return it != forcedStates.of.end() && it->second.nodeId == nodeId && (it->second.states & state) != 0;
}

/// `states` (ForcedState bits; 0: none) are what `el` is made to match from now
/// on. The caller has what that changes restyled.
inline void setForcedStates(const Element* el, uint64_t nodeId, uint8_t states) {
    std::lock_guard<std::mutex> lock(forcedStates.mu);
    if (states) forcedStates.of[el] = {nodeId, states};
    else forcedStates.of.erase(el);
    forcedStates.count.store(static_cast<int>(forcedStates.of.size()), std::memory_order_relaxed);
}

}  // namespace bro::dom
