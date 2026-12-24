// bro.eye.watch: values looked at once a frame (js/eye_watch.js does the
// looking and says what went wrong). Here is the end of the frame it is
// called at.
#include "bronze_host/host_eye_creative.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"

#include <memory>
#include <span>

namespace bro::bronze_host {

namespace {

// The function to call at the end of a frame, while something is watched.
std::unique_ptr<ev::Persistent> g_sampler;

Value setSampler(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isFunction(a[0])) {
        g_sampler.reset();
        return ev::undefined();
    }
    static bool hooked = false;
    if (!hooked) {
        hooked = true;
        hostEngine()->addShutdownHook([] { g_sampler.reset(); hooked = false; });
    }
    g_sampler = std::make_unique<ev::Persistent>(a[0]);
    return ev::undefined();
}

}  // namespace

void fireEyeWatchFrame() {
    if (!g_sampler) return;
    const ev::Persistent fn(g_sampler->get());  // it may take itself away
    const ev::CallResult r = ev::call(fn.get(), ev::undefined(), {});
    if (r.thrown) reportBronzeError("bro.eye.watch", r.value);
}

namespace eye_detail {

Value jsEyeWatch(Value, std::span<const Value> a) {
    if (!hostEngine()) return ev::throwError("bro.eye.watch is unavailable in Worker realms");
    const ev::Persistent what(a.empty() ? ev::undefined() : a[0]);
    const ev::Persistent fn(ev::globalValue("__bro_eye_watch").value);
    const ev::Persistent set(ev::makeFunction(ev::NativeFn(setSampler), 1, "setSampler"));
    const Value args[] = {what.get(), set.get()};
    const ev::CallResult r = ev::call(fn.get(), ev::undefined(), args);
    return r.thrown ? ev::throwValue(r.value) : r.value;
}

}  // namespace eye_detail

}  // namespace bro::bronze_host
