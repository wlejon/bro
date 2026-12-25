// When js/scheduler.js's tasks run (host_scheduler.h), and
// navigator.scheduling.isInputPending.

#include "bronze_host/host_scheduler.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "platform/window_system.h"

#include <algorithm>
#include <chrono>
#include <span>
#include <vector>

extern "C" void bro_scheduler_main();

namespace bro::bronze_host {

namespace {

// Real time a phase of the frame may spend on tasks; one always runs.
constexpr double kPhaseMs = 6.0;

struct RealmTasks {
    uint64_t compartment = 0;
    int top = static_cast<int>(TaskPriority::None);  // its highest priority waiting
    uint64_t reports = 0;                            // how often it has said so
    uint64_t skipped = ~0ull;                        // `reports` when a turn did nothing
};

std::vector<RealmTasks>& realms() {
    thread_local std::vector<RealmTasks> all;
    return all;
}

RealmTasks* realmTasks(uint64_t compartment) {
    for (RealmTasks& r : realms())
        if (r.compartment == compartment) return &r;
    return nullptr;
}

void tellModule(const char* what) {
    const ev::Persistent word(ev::fromUtf8(what));
    const Value args[1] = {word.get()};
    callRealmHook("scheduler", args);
}

// One task and its microtasks.
void runOne() {
    tellModule("run");
    if (ev::microtasksPending()) ev::drainMicrotasks();
    tellModule("done");
}

// A worker has no frames: its loop takes a task at a time from its mailbox.
thread_local bool t_workerTurnPosted = false;
void postWorkerTurn() {
    if (t_workerTurnPosted) return;
    t_workerTurnPosted = true;
    threadMailbox()->post([] {
        t_workerTurnPosted = false;
        runOne();
    });
}

// (priority): the highest priority that waits in this realm now; 3 for none.
Value setTop(Value, std::span<const Value> a) {
    const uint64_t id = currentCompartmentId();
    RealmTasks* r = realmTasks(id);
    if (!r) {
        realms().push_back({id});
        r = &realms().back();
    }
    r->top = std::clamp(i32At(a, 0), 0, static_cast<int>(TaskPriority::None));
    ++r->reports;
    if (!onPageRealmThread() && r->top != static_cast<int>(TaskPriority::None)) postWorkerTurn();
    return ev::undefined();
}

Value inputPending(Value, std::span<const Value> a) {
    return ev::fromBool(onPageRealmThread() && platform::windowSystem().inputPending(boolAt(a, 0)));
}

}  // namespace

void runScheduledTasks(TaskPriority lowest) {
    using Clock = std::chrono::steady_clock;
    if (realms().empty()) return;
    const Clock::time_point start = Clock::now();
    for (RealmTasks& r : realms()) r.skipped = ~0ull;
    for (;;) {
        RealmTasks* best = nullptr;
        for (RealmTasks& r : realms())
            if (r.top <= static_cast<int>(lowest) && r.skipped != r.reports && (!best || r.top < best->top)) best = &r;
        if (!best) return;
        const uint64_t id = best->compartment, before = best->reports;
        Compartment* c = compartmentById(id);
        if (!c || c->dying) {
            dropScheduledTasks(id);
            continue;
        }
        runEntry(c, EntryKind::Async, runOne);
        // An appview suspended at its slice takes its turn when it is resumed.
        if (RealmTasks* r = realmTasks(id); r && r->reports == before) r->skipped = before;
        if (std::chrono::duration<double, std::milli>(Clock::now() - start).count() > kPhaseMs) return;
    }
}

bool scheduledTasksPending() {
    for (const RealmTasks& r : realms())
        if (r.top != static_cast<int>(TaskPriority::None)) return true;
    return false;
}

void dropScheduledTasks(uint64_t compartmentId) {
    std::erase_if(realms(), [&](const RealmTasks& r) { return r.compartment == compartmentId; });
}

void installSchedulerModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("scheduler", argAt(a, 0));
        return ev::undefined();
    });
    native.def("top", 1, setTop);
    native.def("inputPending", 1, inputPending);
    ev::setProperty(global.get(), "__bro_scheduler", native.get());
    ev::runEntry(bro_scheduler_main);
    ev::deleteProperty(global.get(), "__bro_scheduler");
    for (const char* name : {"scheduler", "Scheduler", "Scheduling", "TaskController", "TaskSignal",
                             "TaskPriorityChangeEvent"})
        adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
