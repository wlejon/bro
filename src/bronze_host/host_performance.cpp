// `performance`: the rAF clock behind `now()`, and `timeOrigin`. The entries,
// mark, measure, timing and toJSON are js/performance_entries.js, loaded on the first touch of
// one (host_js_modules.cpp).
//
// `now()` is hostNowMs: the clock of rAF timestamps, going on within a frame.
// It stands still while bro.time is paused, and in headless between the steps
// a test takes.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_performance_entries.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"
#include "embed/embed_bind.h"
#include "embed/embed_repeatable.h"

namespace bro::bronze_host {

namespace {

double perfNowFast() noexcept { return hostNowMs(); }

}  // namespace

Value makePerformanceValue() {
    startPerformanceTiming();
    const double timeOrigin = bronze::embed::wallClockMs() - hostNowMs();
    // An EventTarget, for `resourcetimingbufferfull` and the page's own events.
    const ev::GlobalValue eventTarget = ev::globalValue("EventTarget");
    const ev::CallResult made = eventTarget.found ? ev::construct(eventTarget.value, {}) : ev::CallResult{};
    const bool isTarget = eventTarget.found && !made.thrown && ev::isObject(made.value);
    ObjectBuilder b(ev::bindNamespace(isTarget ? made.value : ev::createObject(), "performance")
                        .fn<&perfNowFast>("now")
                        .get());
    b.set("timeOrigin", ev::fromDouble(timeOrigin));
    return b.get();
}

}  // namespace bro::bronze_host
