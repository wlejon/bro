// Native unit test for bronze_host::HostContext & HostContextScope:
// verifies per-context isolation, nested HostContextScope restoration,
// O(1) lazy typed slot allocation/lookup/reset, and LIFO teardown hooks.

#include "bronze_host/host_context.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

struct DummyState {
    int value = 0;
    std::string label;
};

}  // namespace

int main() {
    using namespace bro::bronze_host;

    HostContext& defaultCtx = hostContext();
    check(defaultCtx.engine == nullptr, "default HostContext starts with null engine");
    check(!defaultCtx.installed, "default HostContext starts uninstalled");

    HostContext ctxA;
    HostContext ctxB;
    ctxA.installed = true;
    ctxA.hdrOutputHolds = 2;
    ctxB.installed = false;
    ctxB.hdrOutputHolds = 7;

    {
        HostContextScope scopeA(ctxA);
        check(&hostContext() == &ctxA, "HostContextScope binds ctxA");
        check(hostContext().installed, "ctxA.installed visible in scopeA");
        check(hostContext().hdrOutputHolds == 2, "ctxA.hdrOutputHolds == 2");
        check(hostContext().slotIfPresent<DummyState>(HostSlot::Timers) == nullptr,
              "slotIfPresent returns null before allocation");

        auto& stA = hostContext().slot<DummyState>(HostSlot::Timers);
        stA.value = 42;
        stA.label = "alpha";
        check(hostContext().slotIfPresent<DummyState>(HostSlot::Timers) == &stA,
              "slotIfPresent returns allocated slot");

        {
            HostContextScope scopeB(ctxB);
            check(&hostContext() == &ctxB, "nested HostContextScope binds ctxB");
            check(!hostContext().installed, "ctxB.installed isolated from ctxA");
            check(hostContext().hdrOutputHolds == 7, "ctxB.hdrOutputHolds == 7");
            check(hostContext().slotIfPresent<DummyState>(HostSlot::Timers) == nullptr,
                  "ctxB slot isolated from ctxA");

            auto& stB = hostContext().slot<DummyState>(HostSlot::Timers);
            stB.value = 99;
            stB.label = "beta";
            check(stB.value == 99 && stA.value == 42, "slot mutations remain isolated");
        }

        check(&hostContext() == &ctxA, "nested scope exit restores ctxA");
        check(hostContext().slot<DummyState>(HostSlot::Timers).label == "alpha",
              "ctxA slot state preserved after nested scope");

        hostContext().resetSlot(HostSlot::Timers);
        check(hostContext().slotIfPresent<DummyState>(HostSlot::Timers) == nullptr,
              "resetSlot clears the slot");
    }

    check(&hostContext() == &defaultCtx, "outer scope exit restores default HostContext");

    std::vector<int> order;
    ctxA.addTeardownHook([&order] { order.push_back(1); });
    ctxA.addTeardownHook([&order] { order.push_back(2); });
    ctxA.addTeardownHook([&order] { order.push_back(3); });
    ctxA.runTeardownHooks();
    check(order.size() == 3 && order[0] == 3 && order[1] == 2 && order[2] == 1,
          "teardown hooks run in LIFO order");

    order.clear();
    ctxA.runTeardownHooks();
    check(order.empty(), "teardown hooks cleared after first run");

    if (g_failures > 0) {
        std::fprintf(stderr, "bro_host_context_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("bro_host_context_test: OK\n");
    return 0;
}
