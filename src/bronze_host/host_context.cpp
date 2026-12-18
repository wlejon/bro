#include "bronze_host/host_context.h"

namespace bro::bronze_host {

namespace {

// Process-default HostContext: intentionally immortal so static teardown at
// process exit never destroys ev::Persistent handles after bronze's thread-
// local GC roots have been released. Engine shutdown runs runTeardownHooks()
// explicitly while the realm is still alive.
HostContext& defaultHostContext() {
    static HostContext* instance = new HostContext();
    return *instance;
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

HostContext& hostContext() {
    return tl_hostContext ? *tl_hostContext : defaultHostContext();
}

HostContextScope::HostContextScope(HostContext& ctx) : prev_(tl_hostContext) {
    tl_hostContext = &ctx;
}

HostContextScope::~HostContextScope() {
    tl_hostContext = prev_;
}

}  // namespace bro::bronze_host
