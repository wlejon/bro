#include "bronze_host/host_context.h"

namespace bro::bronze_host {

namespace {

// Process-default HostContext: never destroyed at process exit, as static
// teardown would destroy ev::Persistent handles after bronze's thread-local GC
// roots have been released. Engine shutdown runs runTeardownHooks() explicitly
// while the realm is still alive, and renewHostContext ends the one of an Engine
// the process outlives.
HostContext*& processHostContext() {
    static HostContext* instance = new HostContext();
    return instance;
}

thread_local HostContext* tl_hostContext = nullptr;

}  // namespace

void HostContext::addTeardownHook(std::function<void()> fn) {
    if (fn) teardownHooks_.push_back(std::move(fn));
}

void HostContext::runTeardownHooks() {
    auto hooks = std::move(teardownHooks_);
    teardownHooks_.clear();
    for (auto it = hooks.rbegin(); it != hooks.rend(); ++it) {
        if (*it) (*it)();
    }
}

void HostContext::clear() {
    runTeardownHooks();
    for (auto slot = slots_.rbegin(); slot != slots_.rend(); ++slot) {
        const std::shared_ptr<void> last = std::move(*slot);
    }
}

HostContext& hostContext() {
    return tl_hostContext ? *tl_hostContext : *processHostContext();
}

void renewHostContext() {
    HostContext*& current = processHostContext();
    // Still the current one while it goes: what its slots' ends reach is there.
    HostContext* const old = current;
    old->clear();
    current = new HostContext();
    delete old;
}

HostContextScope::HostContextScope(HostContext& ctx) : prev_(tl_hostContext) {
    tl_hostContext = &ctx;
}

HostContextScope::~HostContextScope() {
    tl_hostContext = prev_;
}

}  // namespace bro::bronze_host
