// setTimeout / clearTimeout / setInterval / clearInterval for a bronze-compiled
// app, plus the main-thread task queue the other host bindings deliver
// completions through.
// CLOCK AND RESOLUTION.
// This timer table runs on hostClockMs(), the accumulated Engine::onFrame
// deltas (Engine::clock(), scaled by timescale).
//
// WHERE THEY FIRE. fireHostTimers runs once per frame from the bronze frame
// seam, before requestAnimationFrame. Resolution is one frame: timers whose
// deadline has passed fire in creation order.
//
// LIFETIME. A timer's callback lives in an ev::Persistent, which is a GC root.
// A one-shot's entry is erased as it fires, so its root goes with it. An
// interval's does NOT: it is rooted until clearInterval(id) removes it, or the
// process exits. That is the web's behaviour too — an uncleared interval keeps
// its whole closure alive forever — but on the web the tab eventually closes,
// and here the only bound is the process. Nothing reaps them, deliberately:
// a host that dropped a timer the app never cleared would be a silent
// behaviour change, not a leak fix. The warning below is the diagnostic.

#include "bronze_host/host_runtime.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_builder.h"  // argAt / i32At
#include "bronze_host/host_reflect.h"  // hostNumber
#include "bronze_host/host_trusted_types.h"

#include "dom/document.h"
#include "util/log.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

struct TimerEntry {
    int32_t id = 0;
    // Exactly one of `native`, `fn` and `code` fires. `native` is host work
    // scheduled by this layer (AbortSignal.timeout's deadline); `fn` is the
    // app's own callback. They share the table so they share the ordering — a host deadline and an app
    // setTimeout set for the same moment fire in creation order, as two tables
    // could not have agreed on.
    std::function<void()> native;
    ev::Persistent fn;
    // setTimeout("code"): run in place of `fn`.
    std::string code;
    bool isCode = false;
    // setTimeout(fn, delay, a, b) hands a and b to fn. three.js never uses
    // them, but a callback silently called with none is the kind of divergence
    // that surfaces as a wrong render rather than an error.
    std::vector<ev::Persistent> args;
    double dueMs = 0.0;
    double intervalMs = 0.0;
    bool repeating = false;
    // requestIdleCallback: the callback takes an IdleDeadline rather than the
    // app's args, and `timeout` records whether the deadline was the timeout.
    bool idle = false;
    double idleTimeoutMs = 0.0;
    dom::Document* doc = nullptr;
};

struct HostTimerState {
    std::vector<TimerEntry> timers;
    std::deque<std::function<void()>> tasks;
    int32_t nextTimerId = 1;
    bool timerCountWarned = false;
};

// High enough that no honest app reaches it and low enough to catch a runaway
// while the log is still readable. Warned once: the point is to name the leak,
// not to narrate it.
constexpr size_t kTimerCountWarnAt = 1024;

HostTimerState& timerState() {
    return hostContext().slot<HostTimerState>(HostSlot::Timers);
}

HostTimerState* timerStateIfPresent() {
    return hostContext().slotIfPresent<HostTimerState>(HostSlot::Timers);
}

std::vector<TimerEntry>& timers() { return timerState().timers; }
std::deque<std::function<void()>>& tasks() { return timerState().tasks; }

// A timer's delay is a 32-bit integer on the web: one past its range wraps,
// and a negative or non-finite one is 0. Fractions are kept.
double webDelay(double given) {
    constexpr double kRange = 4294967296.0;
    if (!std::isfinite(given)) return 0.0;
    if (given >= kRange / 2 || given < -kRange / 2) {
        given = std::fmod(std::trunc(given), kRange);
        if (given >= kRange / 2) given -= kRange;
        else if (given < -kRange / 2) given += kRange;
    }
    return std::max(given, 0.0);
}

// A deadline is counted from its frame's time, so that a timer of a frame's
// length comes every frame; before the first frame, or in one that has run
// long, from the time it is, or it would come at once.
double deadlineBase() {
    constexpr double kLongFrameMs = 25.0;
    const double frame = hostClockMs(), now = hostNowMs();
    return hostClockFramed() && now - frame < kLongFrameMs ? frame : now;
}

Value addTimer(std::span<const Value> a, bool repeating) {
    if (a.empty()) return ev::throwTypeError("setTimeout/setInterval: 1 argument required");
    TimerEntry entry;
    entry.fn = ev::Persistent(a[0]);
    for (size_t i = 2; i < a.size(); ++i) entry.args.emplace_back(a[i]);
    const ev::Persistent delayArg(argAt(a, 1));
    // Anything but a function is code: its text, compiled each time it runs.
    // Reading it, and the delay, may run the page's toString and valueOf.
    if (!ev::isFunction(entry.fn.get())) {
        entry.code = trustedSinkText(entry.fn.get(), TrustedKind::Script,
                                     repeating ? "Window setInterval" : "Window setTimeout");
        entry.isCode = true;
        entry.fn.set(ev::undefined());
        entry.args.clear();
    }
    const double delay = webDelay(ev::isUndefined(delayArg.get()) ? 0.0 : hostNumber(delayArg.get()));

    HostTimerState& ts = timerState();
    entry.id = ts.nextTimerId++;
    entry.dueMs = deadlineBase() + delay;
    entry.intervalMs = delay;
    entry.repeating = repeating;
    entry.doc = currentHostDocument();

    auto& list = ts.timers;
    list.push_back(std::move(entry));
    if (!ts.timerCountWarned && list.size() >= kTimerCountWarnAt) {
        ts.timerCountWarned = true;
        LOG_WARN("bronze_host: %zu live timers. Every one roots its callback and "
                 "everything the callback closes over until clearTimeout/"
                 "clearInterval removes it; nothing else reaps them.",
                 list.size());
    }
    return ev::fromDouble(static_cast<double>(list.back().id));
}

// requestIdleCallback(fn, {timeout}) — an idle period here is the next frame:
// the engine has no notion of a busy main thread between frames (there is
// no other task source), so the callback runs on the next tick with a
// 50 ms budget, which is the spec's cap on an idle period. `didTimeout` is
// true only when the app gave a timeout and the frame arrived after it.
Value addIdleCallback(std::span<const Value> a) {
    Value fn = argAt(a, 0);
    if (!ev::isFunction(fn)) {
        return ev::throwTypeError("requestIdleCallback: the first argument must be a function");
    }
    TimerEntry entry;
    entry.id = timerState().nextTimerId++;
    entry.fn = ev::Persistent(fn);
    entry.dueMs = hostClockMs();
    entry.idle = true;
    Value opts = argAt(a, 1);
    if (ev::isObject(opts)) {
        Value t = ev::getProperty(opts, "timeout");
        if (ev::isNumber(t) && ev::toDouble(t) > 0.0) entry.idleTimeoutMs = ev::toDouble(t);
    }
    entry.doc = currentHostDocument();
    timers().push_back(std::move(entry));
    return ev::fromDouble(static_cast<double>(timers().back().id));
}

Value makeIdleDeadline(bool didTimeout) {
    const double start = hostNowMs();
    ObjectBuilder b;
    b.set("didTimeout", ev::fromBool(didTimeout));
    b.def("timeRemaining", 0, [start](Value, std::span<const Value>) {
        double left = 50.0 - (hostNowMs() - start);
        return ev::fromDouble(left > 0.0 ? left : 0.0);
    });
    return b.get();
}

Value clearTimer(std::span<const Value> a) {
    const int32_t id = i32At(a, 0);
    auto& list = timers();
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->id == id) {
            list.erase(it);
            break;
        }
    }
    return ev::undefined();
}

}  // namespace

// ---------------------------------------------------------------------------
// The main-thread task queue
// ---------------------------------------------------------------------------

void postHostTask(std::function<void()> task) {
    tasks().push_back(std::move(task));
}

int32_t hostSetTimeout(std::function<void()> task, double delayMs) {
    if (!(delayMs > 0.0)) delayMs = 0.0;  // NaN and negatives clamp, as HTML's do
    TimerEntry entry;
    entry.id = timerState().nextTimerId++;
    entry.native = std::move(task);
    entry.dueMs = deadlineBase() + delayMs;
    entry.intervalMs = delayMs;
    entry.repeating = false;
    timers().push_back(std::move(entry));
    return timers().back().id;
}

void drainHostTasks() {
    auto& queue = tasks();
    if (queue.empty()) return;
    // Move the batch out before running any of it, so a task that posts another
    // task — an onload handler that starts the next load — queues it for the
    // NEXT frame and one frame cannot starve on a self-feeding chain. Same rule
    // the rAF queue follows (dom_globals.cpp), for the same reason.
    std::deque<std::function<void()>> batch;
    batch.swap(queue);
    // Each with its microtasks: what a promise it settled does comes before
    // the next task, and a rejection it left is known to be unhandled then.
    for (auto& task : batch) {
        task();
        ev::drainMicrotasks();
    }
}

double nextHostTimerDueMs() {
    HostTimerState* ts = timerStateIfPresent();
    if (!ts) return std::numeric_limits<double>::infinity();
    if (!ts->tasks.empty()) return -std::numeric_limits<double>::infinity();
    double due = std::numeric_limits<double>::infinity();
    for (const TimerEntry& entry : ts->timers) due = std::min(due, entry.dueMs);
    return due;
}

// ---------------------------------------------------------------------------
// Firing
// ---------------------------------------------------------------------------

void fireHostTimers(double nowMs) {
    auto& list = timers();
    if (list.empty()) return;

    // Decide the batch BEFORE running any of it. A callback that adds a timer
    // must not have it fire in the same tick (that is how a setTimeout(0) loop
    // becomes an infinite one), and a callback that clears a sibling must be
    // obeyed — which the re-find by id below is what honours.
    struct Due {
        double dueMs;
        int32_t id;
    };
    std::vector<Due> due;
    for (const TimerEntry& entry : list) {
        if (entry.dueMs <= nowMs) due.push_back({entry.dueMs, entry.id});
    }
    if (due.empty()) return;
    // HTML fires same-deadline timers in creation order, and ids are handed out
    // in creation order.
    std::sort(due.begin(), due.end(), [](const Due& x, const Due& y) {
        return x.dueMs != y.dueMs ? x.dueMs < y.dueMs : x.id < y.id;
    });

    for (const Due& d : due) {
        auto it = std::find_if(list.begin(), list.end(),
                               [&](const TimerEntry& e) { return e.id == d.id; });
        if (it == list.end()) continue;  // cleared by an earlier callback

        // Take what the call needs, then settle the table BEFORE calling. A
        // one-shot is already gone, so clearTimeout from inside its own
        // callback is the no-op it is on the web; a repeat already carries its
        // next deadline, so clearInterval from inside removes a live entry and
        // actually stops it. Settling afterwards would resurrect a timer the
        // callback had just cleared.
        std::function<void()> native = it->native;
        ev::Persistent fn = it->fn;
        std::vector<ev::Persistent> args = it->args;
        dom::Document* entryDoc = it->doc;
        const bool isCode = it->isCode;
        std::string code = it->code;
        const bool idle = it->idle;
        const bool didTimeout = idle && it->idleTimeoutMs > 0.0 && nowMs - it->dueMs >= it->idleTimeoutMs;
        if (it->repeating) {
            // Advance from the DEADLINE, so a long frame does not stretch the
            // interval — but skip whole missed periods instead of firing a
            // catch-up burst: a 16 ms interval across a 500 ms stall is thirty
            // calls nobody asked for, and the engine's own clock already
            // freezes rather than accumulating while paused.
            double next = it->dueMs + it->intervalMs;
            if (next <= nowMs) next = nowMs + it->intervalMs;
            it->dueMs = next;
        } else {
            list.erase(it);
        }
        // `it` is dead from here on — the call below can push onto `list`
        // (another setTimeout) and reallocate it. Nothing after this point
        // touches the iterator; the next round re-finds by id.

        if (native) {
            native();
            ev::drainMicrotasks();
            continue;
        }

        if (isCode) {
            runEntry(entryDoc, EntryKind::Async, [code = std::move(code)] {
                engine::Engine* eng = hostEngine();
                if (!eng) return;
                const ev::CallResult r = evalScriptJitResult(*eng, code, "<timer>", nullptr, /*moduleFile=*/false,
                                                             ScriptGoal::ClassicScript);
                if (r.thrown) reportBronzeError("timer", r.value);
            });
            ev::drainMicrotasks();
            continue;
        }

        // An entry of the compartment of the document that set it: the call,
        // the IdleDeadline made for it and the report of what it throws are
        // all that realm's. A compartment torn down since gets nothing.
        runEntry(entryDoc, EntryKind::Async,
                 [fn = std::move(fn), args = std::move(args), idle, didTimeout]() mutable {
                     if (idle) {
                         args.clear();
                         args.emplace_back(makeIdleDeadline(didTimeout));
                     }
                     std::vector<Value> argv;
                     argv.reserve(args.size());
                     for (ev::Persistent& arg : args) argv.push_back(arg.get());
                     // Nothing has allocated since the argv reads, so every
                     // Value in it is current when `call` roots them.
                     ev::CallResult r = ev::call(fn.get(), ev::undefined(),
                                                 std::span<const Value>(argv.data(), argv.size()));
                     if (r.thrown) reportBronzeError("timer", r.value);
                 });
        ev::drainMicrotasks();  // a timer is a task: its promise jobs come before the next
    }
}

// ---------------------------------------------------------------------------
// Install
// ---------------------------------------------------------------------------

void installTimerGlobals() {
    // The registration defines the global object's property too.
    auto install = [](const char* name, Value fnIn) {
        const Rooted fn(fnIn);
        ev::registerGlobal(name, fn);
    };
    install("setTimeout", ev::makeFunction(
        [](Value, std::span<const Value> a) { return addTimer(a, /*repeating=*/false); }, 2));
    install("clearTimeout", ev::makeFunction(
        [](Value, std::span<const Value> a) { return clearTimer(a); }, 1));
    install("setInterval", ev::makeFunction(
        [](Value, std::span<const Value> a) { return addTimer(a, /*repeating=*/true); }, 2));
    install("clearInterval", ev::makeFunction(
        [](Value, std::span<const Value> a) { return clearTimer(a); }, 1));
    install("requestIdleCallback", ev::makeFunction(
        [](Value, std::span<const Value> a) { return addIdleCallback(a); }, 2));
    // Same table, same ids: cancelIdleCallback(id) is clearTimeout(id).
    install("cancelIdleCallback", ev::makeFunction(
        [](Value, std::span<const Value> a) { return clearTimer(a); }, 1));
    // The DOM queues its own tasks (selectionchange) through this queue, and
    // so does bronze, for the jobs HTML makes tasks (a MessagePort's message:
    // after the microtasks queued with it, which React's scheduler relies on).
    dom::Document::setTaskPoster(&postHostTask);
    ev::setHostTaskPoster(&postHostTask);
}

void clearHostTimers() {
    if (HostTimerState* ts = timerStateIfPresent()) {
        ts->timers.clear();
        ts->tasks.clear();
    }
}

void clearHostTimersForDocument(dom::Document* doc) {
    HostTimerState* ts = timerStateIfPresent();
    if (!ts || !doc) return;
    auto it = std::remove_if(ts->timers.begin(), ts->timers.end(),
                             [doc](const TimerEntry& t) { return t.doc == doc; });
    ts->timers.erase(it, ts->timers.end());
}

}  // namespace bro::bronze_host
