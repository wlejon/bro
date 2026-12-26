// `bro.camera` (docs/camera-api.js): cameras through brovideo, and cameras
// made of pictures the program feeds. An open Camera stays open, and its
// callbacks alive, until it is closed, refused, or the app ends; the JS object
// is only a handle on it.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"
#include "util/main_loop_wake.h"
#include "video/camera_feed.h"

#include "embed/embed_access.h"
#include "embed/embed_bind.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using brovideo::CameraFrame;
using video::CameraFeed;

struct OpenCamera {
    std::shared_ptr<CameraFeed> feed;  // null once closed
    bool made = false;
    std::string id, name;
    brovideo::CameraMode mode;
    ev::Persistent onFrame, onError;
    std::optional<uint64_t> told;  // the last picture onFrame had
    ev::HeldAccessId held = 0;
    engine::Engine* owner = nullptr;  // whose page opened it
};
using CameraPtr = std::shared_ptr<OpenCamera>;

// Work a camera is slow at, on a thread of its own; `then` runs on the page's
// with the promise once it is done.
struct State;

struct Pending {
    std::future<void> work;
    ev::Persistent promise;
    std::function<void(Value promise)> then;
    std::function<void(State&)> onStale;
    uint64_t generation = 0;
};

struct State {
    std::vector<CameraPtr> open;
    std::vector<std::unique_ptr<Pending>> pending;
    bool pumped = false;
    uint64_t generation = 0;
};

// Each Engine's own: two on one thread end at different times, and one's
// cameras outlive the other. Emptied by its shutdown hook; the map itself is
// never destroyed at exit.
std::unordered_map<engine::Engine*, std::unique_ptr<State>>& states() {
    static auto* all = new std::unordered_map<engine::Engine*, std::unique_ptr<State>>();
    return *all;
}

State& stateOf(engine::Engine* eng) {
    std::unique_ptr<State>& s = states()[eng];
    if (!s) s = std::make_unique<State>();
    return *s;
}

State& state() { return stateOf(hostEngine()); }

HostClass& cameraClass() {
    static HostClass cls;
    return cls;
}

double steadyMs(int64_t ns) { return double(ns) * 1e-6; }

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void frameInto(ev::ObjectBuilder& o, const CameraFrame& f) {
    o.set("index", ev::fromDouble(double(f.index)));
    o.set("takenMs", ev::fromDouble(steadyMs(f.taken_ns)));
    o.set("ageMs", ev::fromDouble(steadyMs(steadyNs() - f.taken_ns)));
}

Value frameObject(const CameraFrame& f) {
    ev::ObjectBuilder o;
    frameInto(o, f);
    o.set("width", ev::fromDouble(f.width));
    o.set("height", ev::fromDouble(f.height));
    return o.get();
}

Value newError(const std::string& message) {
    const ev::GlobalValue ctor = ev::globalValue("Error");
    if (!ctor.found) return ev::fromUtf8(message);
    const ev::Persistent fn(ctor.value);
    const ev::Persistent msg(ev::fromUtf8(message));
    const Value arg = msg.get();
    return ev::construct(fn.get(), std::span<const Value>(&arg, 1)).value;
}

void rejectWith(Value promise, const std::string& message) {
    ev::Persistent p(promise);
    ev::Persistent err(newError(message));
    ev::rejectPromise(p.get(), err.get());
}

// Lets the camera go on another thread: it can take a good part of a second.
void closeCamera(const CameraPtr& c) {
    if (!c->feed) return;
    ev::releaseAccess(std::exchange(c->held, 0));
    auto p = std::make_unique<Pending>();
    p->work = std::async(std::launch::async, [feed = std::exchange(c->feed, nullptr)]() mutable { feed.reset(); });
    State& s = stateOf(c->owner);
    s.pending.push_back(std::move(p));
    c->onFrame.set(ev::undefined());
    c->onError.set(ev::undefined());
    std::erase(s.open, c);
}

void failCamera(const CameraPtr& c, Value error) {
    ev::Persistent err(error);
    ev::Persistent fn(c->onError.get());
    closeCamera(c);
    if (ev::isFunction(fn.get())) {
        const Value arg = err.get();
        ev::call(fn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
    }
}

void tellNewest(const CameraPtr& c) {
    CameraFrame f;
    if (!c->feed || !ev::isFunction(c->onFrame.get()) || !c->feed->newest(f) || c->told == f.index) return;
    c->told = f.index;
    const Value arg = frameObject(f);
    ev::call(c->onFrame.get(), ev::undefined(), std::span<const Value>(&arg, 1));
}

void pump(State& s) {
    std::vector<std::unique_ptr<Pending>> done;
    for (auto& p : s.pending)
        if (p->work.wait_for(std::chrono::seconds(0)) == std::future_status::ready) done.push_back(std::move(p));
    std::erase(s.pending, nullptr);
    bool ranJs = false;
    for (auto& p : done) {
        if (p->generation != s.generation) {
            if (p->onStale) p->onStale(s);
            continue;
        }
        if (p->then) {
            p->then(p->promise.get());
            ranJs = true;
        }
    }

    // (A callback may open or close cameras.)
    const std::vector<CameraPtr> open = s.open;
    for (const CameraPtr& c : open) {
        tellNewest(c);
        if (!c->feed || !c->feed->camera()) continue;
        const std::string trouble = c->feed->camera()->trouble();
        if (!trouble.empty()) failCamera(c, newError("bro.camera: " + c->name + ": " + trouble));
    }
    if (ranJs && ev::microtasksPending()) ev::drainMicrotasks();
}

void installPump() {
    auto* eng = hostEngine();
    if (!eng || std::exchange(stateOf(eng).pumped, true)) return;
    eng->addFramePump([eng] {
        if (const auto it = states().find(eng); it != states().end()) pump(*it->second);
    });
    eng->addShutdownHook([eng] {
        const auto it = states().find(eng);
        if (it == states().end()) return;
        while (!it->second->open.empty()) {
            const CameraPtr last = it->second->open.back();
            closeCamera(last);
        }
        states().erase(it);  // waits for what is pending
    });
}

Value later(std::function<void()> work, std::function<void(Value)> then, std::function<void(State&)> onStale = {}) {
    installPump();
    auto p = std::make_unique<Pending>();
    ev::Persistent promise(ev::createPromise());
    p->promise.set(promise.get());
    p->then = std::move(then);
    p->onStale = std::move(onStale);
    p->generation = state().generation;
    p->work = std::async(std::launch::async, [work = std::move(work)] {
        work();
        util::wakeMainLoop();
    });
    state().pending.push_back(std::move(p));
    return promise.get();
}

CameraPtr* self(Value v) { return static_cast<CameraPtr*>(cameraClass().unwrap(v)); }

std::optional<double> number(Value obj, const char* key) {
    const Value v = ev::getProperty(obj, key);
    return ev::isNumber(v) ? std::optional<double>(ev::toDouble(v)) : std::nullopt;
}

// A camera's own setting; 'auto' hands it back to the camera.
std::optional<double> setting(Value obj, const char* key, double automatic, double scale = 1.0) {
    const Value v = ev::getProperty(obj, key);
    if (ev::isString(v) && ev::toUtf8(v) == "auto") return automatic;
    return ev::isNumber(v) ? std::optional<double>(ev::toDouble(v) * scale) : std::nullopt;
}

brovideo::CameraControls controlsOf(const ev::Persistent& obj) {
    brovideo::CameraControls c;
    c.exposure = setting(obj.get(), "exposure", 0.0, 0.001);  // ms
    c.gain = number(obj.get(), "gain");
    c.focus = setting(obj.get(), "focus", -1.0);
    c.white_balance = setting(obj.get(), "whiteBalance", 0.0);
    return c;
}

uint32_t pixels(Value obj, const char* key, uint32_t otherwise) {
    const auto v = number(obj, key);
    return v && std::isfinite(*v) ? uint32_t(std::clamp(*v, 0.0, 65536.0)) : otherwise;
}

Value modeObject(const brovideo::CameraMode& m) {
    ev::ObjectBuilder o;
    o.set("width", ev::fromDouble(m.width));
    o.set("height", ev::fromDouble(m.height));
    o.set("fps", ev::fromDouble(m.fps));
    o.set("wire", ev::fromUtf8(brovideo::camera_wire_name(m.wire)));
    return o.get();
}

void decorate(ev::ObjectBuilder& proto) {
    proto.accessor("id", [](Value v, std::span<const Value>) -> Value {
        CameraPtr* c = self(v);
        return c ? ev::fromUtf8((*c)->id) : ev::undefined();
    });
    proto.accessor("name", [](Value v, std::span<const Value>) -> Value {
        CameraPtr* c = self(v);
        return c ? ev::fromUtf8((*c)->name) : ev::undefined();
    });
    proto.accessor("active", [](Value v, std::span<const Value>) -> Value {
        CameraPtr* c = self(v);
        return ev::fromBool(c && (*c)->feed);
    });
    proto.accessor("mode", [](Value v, std::span<const Value>) -> Value {
        CameraPtr* c = self(v);
        return c && !(*c)->made ? modeObject((*c)->mode) : ev::null();
    });
    proto.accessor("frame", [](Value v, std::span<const Value>) -> Value {
        CameraPtr* c = self(v);
        CameraFrame f;
        return c && (*c)->feed && (*c)->feed->newest(f) ? frameObject(f) : ev::null();
    });
    proto.def("read", 1, [](Value v, std::span<const Value> a) -> Value {
        CameraPtr* c = self(v);
        if (!c) return ev::throwTypeError("Camera.read: not a Camera");
        const CameraPtr kept = *c;
        uint32_t x = 0, y = 0, w = ~0u, h = ~0u;
        if (!a.empty() && ev::isObject(a[0])) {
            const ev::Persistent rect(a[0]);
            x = pixels(rect.get(), "x", x);
            y = pixels(rect.get(), "y", y);
            w = pixels(rect.get(), "width", w);
            h = pixels(rect.get(), "height", h);
        }
        CameraFrame f;
        std::vector<uint8_t> rgba;
        if (!kept->feed || !kept->feed->read(x, y, w, h, rgba, f)) return ev::null();
        ev::ObjectBuilder o;
        frameInto(o, f);
        o.set("x", ev::fromDouble(x));
        o.set("y", ev::fromDouble(y));
        o.set("width", ev::fromDouble(w));
        o.set("height", ev::fromDouble(h));
        ev::Persistent data(makeUint8Array(rgba));
        o.set("data", data.get());
        return o.get();
    });
    proto.def("feed", 4, [](Value v, std::span<const Value> a) -> Value {
        CameraPtr* c = self(v);
        if (!c) return ev::throwTypeError("Camera.feed: not a Camera");
        const CameraPtr kept = *c;
        if (!kept->made) return ev::throwTypeError("Camera.feed: only a camera from bro.camera.virtual() is fed");
        if (!kept->feed) return ev::throwError("Camera.feed: the camera is closed");
        if (a.size() < 3 || !ev::isNumber(a[1]) || !ev::isNumber(a[2]))
            return ev::throwTypeError("Camera.feed: expected (rgba, width, height, [takenMs])");
        const double w = ev::toDouble(a[1]), h = ev::toDouble(a[2]);
        const double taken = a.size() > 3 && ev::isNumber(a[3]) ? ev::toDouble(a[3]) : 0.0;
        const ev::TypedArrayInfo info = ev::typedArrayInfo(a[0]);
        if (!info || (info.elementKind != ev::elements::Uint8 && info.elementKind != ev::elements::Uint8Clamped))
            return ev::throwTypeError("Camera.feed: rgba must be a Uint8Array or Uint8ClampedArray");
        if (!(w >= 1 && h >= 1 && w <= 16384 && h <= 16384) || info.byteLength < size_t(w) * size_t(h) * 4)
            return ev::throwRangeError("Camera.feed: rgba is smaller than width * height * 4");
        kept->feed->feed(info.data, uint32_t(w), uint32_t(h), taken > 0.0 ? int64_t(taken * 1e6) : 0);
        tellNewest(kept);
        return ev::undefined();
    });
    proto.def("set", 1, [](Value v, std::span<const Value> a) -> Value {
        CameraPtr* c = self(v);
        if (!c) return ev::throwTypeError("Camera.set: not a Camera");
        if (a.empty() || !ev::isObject(a[0])) return ev::throwTypeError("Camera.set: expected { exposure, gain, ... }");
        const CameraPtr kept = *c;
        const ev::Persistent opts(a[0]);
        const brovideo::CameraControls controls = controlsOf(opts);
        return ev::fromBool(kept->feed && kept->feed->camera() && kept->feed->camera()->set_controls(controls));
    });
    proto.def("stats", 0, [](Value v, std::span<const Value>) -> Value {
        CameraPtr* c = self(v);
        if (!c || !(*c)->feed || !(*c)->feed->camera()) return ev::null();
        const brovideo::CameraStats s = (*c)->feed->camera()->stats();
        ev::ObjectBuilder o;
        o.set("frames", ev::fromDouble(double(s.frames)));
        o.set("late", ev::fromDouble(double(s.late)));
        o.set("fps", ev::fromDouble(s.fps));
        o.set("arrivalMs", ev::fromDouble(s.arrival_ms));
        return o.get();
    });
    proto.def("close", 0, [](Value v, std::span<const Value>) -> Value {
        if (CameraPtr* c = self(v)) {
            const CameraPtr kept = *c;
            closeCamera(kept);
        }
        return ev::undefined();
    });
}

CameraPtr newCamera(const ev::Persistent& opts) {
    auto c = std::make_shared<OpenCamera>();
    c->owner = hostEngine();
    if (ev::isObject(opts.get())) {
        Value v = ev::getProperty(opts.get(), "onFrame");
        if (ev::isFunction(v)) c->onFrame.set(v);
        v = ev::getProperty(opts.get(), "onError");
        if (ev::isFunction(v)) c->onError.set(v);
    }
    return c;
}

Value handleFor(const CameraPtr& c) { return cameraClass().createInstance(std::make_unique<CameraPtr>(c)); }

constexpr const char* kSee = "see through the camera";

// The camera is open: hold it under the grant, and hand it to the program.
void opened(const CameraPtr& c, Value promise) {
    const ev::Persistent p(promise);
    c->id = c->feed->camera()->info().id;
    c->name = c->feed->camera()->info().name;
    c->mode = c->feed->camera()->mode();
    state().open.push_back(c);
    // (The grant may have been taken back while it opened.)
    if (const std::string refused = ev::checkAccessWithoutAsking(ev::AccessKind::Camera, kSee); !refused.empty()) {
        closeCamera(c);
        const ev::Persistent e(ev::newAccessError(refused));
        ev::rejectPromise(p.get(), e.get());
        return;
    }
    if (ev::accessGateActive()) {
        c->held = ev::holdAccess(ev::AccessKind::Camera, kSee,
                                 [weak = std::weak_ptr<OpenCamera>(c)](const std::string& refusal) {
                                     const CameraPtr cam = weak.lock();
                                     if (!cam) return;
                                     cam->held = 0;
                                     failCamera(cam, ev::newAccessError(refusal));
                                 });
    }
    c->feed->listen([](const CameraFrame&) { util::wakeMainLoop(); });
    const ev::Persistent handle(handleFor(c));
    ev::resolvePromise(p.get(), handle.get());
}

Value openCamera(Value options) {
    const ev::Persistent opts(options);
    if (const std::string refused = ev::checkAccess(ev::AccessKind::Camera, kSee); !refused.empty())
        return ev::rejectedAccessPromise(refused);
    const CameraPtr c = newCamera(opts);
    brovideo::CameraConfig config;
    if (ev::isObject(opts.get())) {
        const Value id = ev::getProperty(opts.get(), "id");
        if (ev::isString(id)) config.id = ev::toUtf8(id);
        config.width = pixels(opts.get(), "width", config.width);
        config.height = pixels(opts.get(), "height", config.height);
        config.fps = number(opts.get(), "fps").value_or(config.fps);
        config.controls = controlsOf(opts);
    }
    auto err = std::make_shared<std::string>();
    auto feedSlot = std::make_shared<std::shared_ptr<CameraFeed>>();
    return later(
        [feedSlot, config, err] { *feedSlot = CameraFeed::open(config, err.get()); },
        [c, feedSlot, err](Value promise) {
            c->feed = std::move(*feedSlot);
            if (c->feed) opened(c, promise);
            else rejectWith(promise, "bro.camera.open: " + *err);
        },
        [feedSlot](State& s) {
            if (!*feedSlot) return;
            auto p = std::make_unique<Pending>();
            p->generation = s.generation;
            p->work = std::async(std::launch::async,
                                 [feed = std::exchange(*feedSlot, nullptr)]() mutable { feed.reset(); });
            s.pending.push_back(std::move(p));
        });
}

template <class T, class ToJs>
void resolveList(Value promise, const std::vector<T>& items, ToJs toJs) {
    const ev::Persistent p(promise);
    const ev::Persistent list(ev::hostArrayOf(items.size(), [&](size_t i) { return toJs(items[i]); }));
    ev::resolvePromise(p.get(), list.get());
}

}  // namespace

void shutdownCameraForReload() {
    State& s = state();
    ++s.generation;
    while (!s.open.empty()) {
        const CameraPtr last = s.open.back();
        closeCamera(last);
    }
    for (auto& p : s.pending) {
        p->promise.set(ev::undefined());
        p->then = nullptr;
    }
}

void installCameraApi(Value broRoot) {
    const ev::Persistent root(broRoot);
    const ev::Persistent ns(ev::getProperty(root.get(), "camera"));
    if (!ev::isObject(ns.get())) return;
    if (!cameraClass().installed()) cameraClass().install("Camera", 0, nullptr, decorate, false);

    ev::ObjectBuilder cam(ns.get());
    cam.def("devices", 0, [](Value, std::span<const Value>) -> Value {
        auto found = std::make_shared<std::vector<brovideo::CameraInfo>>();
        return later([found] { *found = brovideo::cameras(); },
                     [found](Value promise) {
                         resolveList(promise, *found, [](const brovideo::CameraInfo& c) {
                             ev::ObjectBuilder o;
                             o.set("id", ev::fromUtf8(c.id));
                             o.set("name", ev::fromUtf8(c.name));
                             return o.get();
                         });
                     });
    });
    cam.def("modes", 1, [](Value, std::span<const Value> a) -> Value {
        const std::string id = !a.empty() && ev::isString(a[0]) ? ev::toUtf8(a[0]) : std::string();
        if (const std::string refused = ev::checkAccess(ev::AccessKind::Camera, kSee); !refused.empty())
            return ev::rejectedAccessPromise(refused);
        auto found = std::make_shared<std::vector<brovideo::CameraMode>>();
        auto err = std::make_shared<std::string>();
        return later([id, found, err] { *found = brovideo::camera_modes(id, err.get()); },
                     [found, err](Value promise) {
                         if (found->empty() && !err->empty()) rejectWith(promise, "bro.camera.modes: " + *err);
                         else resolveList(promise, *found, modeObject);
                     });
    });
    cam.def("open", 1, [](Value, std::span<const Value> a) -> Value {
        return openCamera(a.empty() ? ev::undefined() : a[0]);
    });
    cam.def("virtual", 1, [](Value, std::span<const Value> a) -> Value {
        installPump();
        const ev::Persistent opts(a.empty() ? ev::undefined() : a[0]);
        const CameraPtr c = newCamera(opts);
        c->made = true;
        c->name = "virtual";
        c->feed = CameraFeed::made();
        state().open.push_back(c);
        return handleFor(c);
    });
}

}  // namespace bro::bronze_host
