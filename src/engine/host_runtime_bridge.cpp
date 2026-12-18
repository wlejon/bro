#include "engine/host_runtime_bridge.h"

#include <atomic>

namespace bro::engine {

namespace {
HostRuntimeBridge& defaultHostRuntimeBridge() {
    static HostRuntimeBridge instance;
    return instance;
}
std::atomic<HostRuntimeBridge*> g_bridge{nullptr};
} // namespace

HostRuntimeBridge& hostRuntimeBridge() {
    HostRuntimeBridge* b = g_bridge.load(std::memory_order_acquire);
    return b ? *b : defaultHostRuntimeBridge();
}

void setHostRuntimeBridge(HostRuntimeBridge* bridge) {
    g_bridge.store(bridge, std::memory_order_release);
}

void wakeHostServerWaitTrampoline() {
    hostRuntimeBridge().wakeHostServerWait();
}

} // namespace bro::engine
