// `__bro_rtc_transform`, what js/rtc_transform.js is written over, on the page
// and in a worker:
//   worker                              whether this is one
//   make()                              a tap (net/rtc/media/frame_tap.h)
//   post(worker, tap, data, transfer)   to `rtctransform` there; false for what is no Worker
// A tap is shared by the two threads, each with an object of its own for it.

#include "bronze_host/host_rtc.h"

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "net/rtc/media/frame_tap.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_rtc_transform_main();

namespace bro::bronze_host {

using namespace net::rtc;

namespace {

using TapRef = std::shared_ptr<FrameTap>;

HostClass g_tapClass;
thread_local bool t_taking = false;   // this worker has had one

Value numbersValue(const auto& all) {
    return hostArrayOf(all.size(), [&](size_t i) { return ev::fromDouble(all[i]); });
}

Value frameValue(const TappedFrame& f, bool video, bool received) {
    ObjectBuilder o;
    o.set("id", ev::fromDouble(static_cast<double>(f.id)));
    o.set("video", ev::fromBool(video));
    o.set("key", ev::fromBool(f.frame.key));
    o.set("encoding", ev::fromDouble(f.frame.encoding));
    o.set("data", ev::createArrayBuffer(f.frame.bytes));
    o.set("ssrc", ev::fromDouble(f.ssrc));
    o.set("payloadType", ev::fromDouble(f.payloadType));
    o.set("csrcs", numbersValue(f.csrcs));
    o.set("timestamp", ev::fromDouble(f.timestamp));
    o.set("mimeType", (video ? "video/" : "audio/") + f.frame.codec);
    // In ms: how long ago it came, or when it was captured by the page's clock.
    if (received) o.set("age", ev::fromDouble(static_cast<double>(TransportHost::now() - f.at) / 1000));
    else o.set("captured", ev::fromDouble(static_cast<double>(f.frame.timestampUs) / 1000));
    if (f.sequence) o.set("sequenceNumber", ev::fromDouble(*f.sequence));
    if (!video) return o.get();
    if (f.number) o.set("frameId", ev::fromDouble(*f.number));
    if (f.needs) o.set("dependencies", numbersValue(*f.needs));
    if (f.width > 0 && f.height > 0) {
        o.set("width", ev::fromDouble(f.width));
        o.set("height", ev::fromDouble(f.height));
    }
    o.set("spatialIndex", ev::fromDouble(f.frame.layers.spatial));
    o.set("temporalIndex", ev::fromDouble(f.frame.layers.temporal));
    return o.get();
}

void decorateTap(ObjectBuilder& b) {
    b.def("take", 0, [](Value t, std::span<const Value>) {
        const TapRef tap = rtcFrameTapOf(t);
        const std::optional<TappedFrame> f = tap ? tap->take() : std::nullopt;
        return f ? frameValue(*f, tap->video(), tap->side() == FrameTap::Side::Receiver) : ev::null();
    });
    // write(id, an ArrayBuffer), whose bytes are copied
    b.def("write", 2, [](Value t, std::span<const Value> a) {
        const TapRef tap = rtcFrameTapOf(t);
        const uint8_t* bytes = nullptr;
        size_t size = 0, element = 0;
        const auto id = satCast<uint64_t>(numAt(a, 0));
        if (!tap || !bufferBytes(argAt(a, 1), &bytes, &size, &element)) return ev::fromBool(false);
        return ev::fromBool(tap->write(id, ByteBuffer(bytes, bytes + size)));
    });
    // askKey(rid or undefined) -> the encoding it comes from, -1 for no such rid
    b.def("askKey", 1, [](Value t, std::span<const Value> a) {
        const TapRef tap = rtcFrameTapOf(t);
        std::optional<std::string> rid;
        if (hasArg(a, 0)) rid = ev::toUtf8(a[0]);
        const std::optional<uint8_t> encoding = tap ? tap->askKey(rid) : std::nullopt;
        return ev::fromDouble(encoding ? *encoding : -1);
    });
    b.def("side", 0, [](Value t, std::span<const Value>) {
        const TapRef tap = rtcFrameTapOf(t);
        const FrameTap::Side side = tap ? tap->side() : FrameTap::Side::None;
        return ev::fromUtf8(side == FrameTap::Side::Sender ? "sender" : side == FrameTap::Side::Receiver ? "receiver" : "");
    });
    b.def("video", 0, [](Value t, std::span<const Value>) {
        const TapRef tap = rtcFrameTapOf(t);
        return ev::fromBool(tap && tap->video());
    });
    b.def("attached", 0, [](Value t, std::span<const Value>) {
        const TapRef tap = rtcFrameTapOf(t);
        return ev::fromBool(tap && tap->attached());
    });
}

/// One of the module's functions, called; what it returned, or undefined.
Value callModule(const char* name, std::span<const Value> args) {
    const ev::Persistent module(ev::globalValue("__bro_rtc_transform").value);
    if (!ev::isObject(module.get())) return ev::undefined();
    const Value fn = ev::getProperty(module.get(), name);
    if (!ev::isFunction(fn)) return ev::undefined();
    const ev::CallResult r = ev::call(fn, module.get(), args);
    if (!r.thrown) return r.value;
    reportBronzeError("__bro_rtc_transform", r.value);
    return ev::undefined();
}

/// The event for a tap a page sent here.
Value beginTransform(std::shared_ptr<void> pipe, Value data) {
    const ev::Persistent root(data);
    if (!ev::globalValue("__bro_rtc_transform").found) return ev::undefined();   // not in this worker
    TapRef tap = std::static_pointer_cast<FrameTap>(std::move(pipe));
    tap->setWake(threadLoopWake());
    t_taking = true;
    const ev::Persistent held(g_tapClass.createInstance(std::make_unique<TapRef>(std::move(tap))));
    const Value args[] = {held.get(), root.get()};
    return callModule("begin", args);
}

}  // namespace

std::shared_ptr<FrameTap> rtcFrameTapOf(Value v) {
    const auto* ref = static_cast<TapRef*>(g_tapClass.unwrap(v));
    return ref ? *ref : nullptr;
}

void installRtcTransforms(bool worker) {
    g_tapClass.install("RtcFrameTap", 0, nullptr, decorateTap, /*global=*/false);
    ObjectBuilder b;
    b.set("worker", ev::fromBool(worker));
    b.def("make", 0, [](Value, std::span<const Value>) {
        return g_tapClass.createInstance(std::make_unique<TapRef>(std::make_shared<FrameTap>()));
    });
    b.def("post", 4, [](Value, std::span<const Value> a) {
        const TapRef tap = rtcFrameTapOf(argAt(a, 1));
        const Value message[] = {argAt(a, 2), argAt(a, 3)};
        return ev::fromBool(tap && postRtcTransform(argAt(a, 0), tap, message));
    });
    ev::registerGlobal("__bro_rtc_transform", b.get());
    ev::runEntry(bro_rtc_transform_main);
    if (!worker) return;   // (the page's names are among kRtcGlobals)
    setRtcTransformHook(&beginTransform);
    for (const char* name : kRtcWorkerGlobals) adoptGlobalProperty(name);
}

void tickRtcTransforms() {
    if (t_taking) callModule("pump", {});
}

}  // namespace bro::bronze_host
