#include "bronze_host/host_headless_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_presence.h"
#include "platform/desktop_badge.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_worker_msg.h"
#include "engine/engine.h"

#include <broaudio/engine.h>
#include "engine/hang_watchdog.h"
#include "render/gpu_breadcrumbs.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "platform/control_protocol.h"
#include "render/animated_image.h"
#include "render/image_store.h"
#include "render/vulkan_compute.h"
#include "util/page_pump.h"

#include <brolink/stream.h>
#include <brolink/wire.h>

#include <chrono>
#include <vector>
#include <string>

#include "scene/scene_graph.h"
#include "scene/gpu_upload_stats.h"

#include "bronze_host/host_extensions.h"
#include "bronze_host/native_window.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <thread>

namespace bro::bronze_host {

Value createSceneGraphValue(scene::SceneGraph* sg, dom::Element* canvas);
Value hostSetPowerFn(Value, std::span<const Value> a);   // native_dunder_power.cpp

namespace {

struct SeenEvent {
    bool any = false;
    std::string type;
    std::string targetTag;
    std::string currentTargetTag;
    int eventPhase = 0;
    bool bubbles = false;
    bool cancelable = false;
    bool isTrusted = false;
    bool defaultPrevented = false;
    double clientX = 0, clientY = 0;
    std::string key;
};

struct HeadlessHooksState {
    std::vector<std::string> callLog;
    SeenEvent lastEvent;
};

HeadlessHooksState& hooksState() {
    return hostContext().slot<HeadlessHooksState>(HostSlot::HeadlessHooks);
}

struct ListenerBehaviour {
    bool preventDefault = false;
    bool stopPropagation = false;
    bool stopImmediatePropagation = false;
};

std::string elementLabel(dom::Element* el) {
    if (!el) return "";
    std::string id = el->getAttribute("id");
    return id.empty() ? el->tagName() : ("#" + id);
}

dom::ListenerOptions readOptions(Value obj, ListenerBehaviour* behaviour) {
    dom::ListenerOptions opts;
    if (!ev::isObject(obj)) return opts;
    auto flag = [&](const char* name) {
        Value v = ev::getProperty(obj, name);
        return !ev::isUndefined(v) && ev::toBool(v);
    };
    opts.capture = flag("capture");
    opts.once = flag("once");
    if (behaviour) {
        behaviour->preventDefault = flag("preventDefault");
        behaviour->stopPropagation = flag("stopPropagation");
        behaviour->stopImmediatePropagation = flag("stopImmediatePropagation");
    }
    return opts;
}

dom::EventCallback makeLoggingListener(std::string tag, ListenerBehaviour behaviour) {
    return [tag = std::move(tag), behaviour](dom::Event& ev) {
        auto& st = hooksState();
        st.callLog.push_back(tag);

        st.lastEvent = SeenEvent{};
        st.lastEvent.any = true;
        st.lastEvent.type = ev.type();
        st.lastEvent.targetTag = elementLabel(ev.target());
        st.lastEvent.currentTargetTag = elementLabel(ev.currentTarget());
        st.lastEvent.eventPhase = ev.eventPhase();
        st.lastEvent.bubbles = ev.bubbles();
        st.lastEvent.cancelable = ev.cancelable();
        st.lastEvent.isTrusted = ev.isTrusted();
        st.lastEvent.defaultPrevented = ev.defaultPrevented();
        if (auto* me = dynamic_cast<dom::MouseEvent*>(&ev)) {
            st.lastEvent.clientX = me->clientX();
            st.lastEvent.clientY = me->clientY();
        }
        if (auto* ke = dynamic_cast<dom::KeyboardEvent*>(&ev)) {
            st.lastEvent.key = ke->key();
        }

        if (behaviour.preventDefault) ev.preventDefault();
        if (behaviour.stopPropagation) ev.stopPropagation();
        if (behaviour.stopImmediatePropagation) ev.stopImmediatePropagation();
    };
}

// Persistent zero-spawn brolink control-socket client for multi-window headless harnesses.
struct HostControlClient {
    std::unique_ptr<brolink::Stream> stream;
    brolink::wire::MessageSplitter split{platform::control::kMaxMessage};
    uint64_t nextId = 1;
};

HostClass g_controlClientClass;

HostControlClient* unwrapControlClient(Value v) {
    if (!ev::isObject(v)) return nullptr;
    return static_cast<HostControlClient*>(g_controlClientClass.unwrap(v));
}

uint32_t jsArrayLen(Value v) {
    if (!ev::isObject(v)) return 0;
    Value lv = ev::getProperty(v, "length");
    if (!ev::isNumber(lv)) return 0;
    double d = ev::toDouble(lv);
    return (d > 0.0 && d < 65536.0) ? static_cast<uint32_t>(d) : 0;
}

std::vector<std::string> jsArrayToArgv(Value v) {
    std::vector<std::string> out;
    const uint32_t n = jsArrayLen(v);
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        ev::Persistent el(ev::getElement(v, i));
        out.push_back(ev::toUtf8(el.get()));
    }
    return out;
}

bool sendControlReq(HostControlClient& c, const std::vector<std::string>& argv) {
    if (!c.stream || argv.empty()) return false;
    return c.stream->write(platform::control::encodeRequest(c.nextId++, argv));
}

bool recvControlReply(HostControlClient& c, std::string& out, std::string& err) {
    namespace control = platform::control;
    if (!c.stream) { err = "control client closed"; return false; }
    brolink::wire::MessageSplitter::Message m;
    char buf[65536];
    for (;;) {
        while (c.split.next(m)) {
            uint64_t rid = 0;
            bool ok = false;
            std::string payload, file;
            if (m.type != control::kReply || !control::decodeReply(m.payload, rid, ok, payload, file)) {
                err = "malformed control reply";
                return false;
            }
            out = ok ? std::move(payload) : ("bro-ctl: " + payload);
            return true;
        }
        const size_t n = c.stream->read(buf, sizeof buf);
        if (n == 0) {
            c.stream.reset();
            err = "control socket closed";
            return false;
        }
        c.split.feed(buf, n);
    }
}

void decorateControlClient(ObjectBuilder& b) {
    b.def("call", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* c = unwrapControlClient(self);
        if (!c || !c->stream) return ev::throwError("HostControlClient.call: closed");
        std::vector<std::string> argv;
        if (a.size() == 1 && ev::isObject(a[0]) && jsArrayLen(a[0]) > 0) {
            argv = jsArrayToArgv(a[0]);
        } else {
            argv.reserve(a.size());
            for (const Value& v : a) argv.push_back(ev::toUtf8(v));
        }
        if (argv.empty()) return ev::throwTypeError("HostControlClient.call: command required");
        if (!sendControlReq(*c, argv)) {
            c->stream.reset();
            return ev::throwError("HostControlClient.call: write failed");
        }
        std::string reply, err;
        if (!recvControlReply(*c, reply, err)) return ev::throwError("HostControlClient.call: " + err);
        return ev::fromUtf8(reply);
    });
    b.def("close", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* c = unwrapControlClient(self)) c->stream.reset();
        return ev::undefined();
    });
}

// __host.visionProbe is implemented in the optional `vision` pack and
// forwarded through host_extensions so bro_bronze_host does not link
// brovisionml or host_vision_*.cpp.

} // namespace

void installHeadlessTestHooks(engine::Engine& engine) {
    g_controlClientClass.install("HostControlClient", 0, nullptr, decorateControlClient);
    ObjectBuilder host;

    host.def("connectControl", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isString(a[0])) return ev::throwTypeError("__host.connectControl(socketPath)");
        if (auto* eng = hostEngine()) requireHarnessSpawnAccess(*eng, "bro-ctl");
        const std::string sock = ev::toUtf8(a[0]);
        std::string err;
        auto stream = brolink::connect_local(sock, &err);
        if (!stream) return ev::null();
        auto c = std::make_unique<HostControlClient>();
        c->stream = std::move(stream);
        return g_controlClientClass.createInstance(std::move(c));
    });

    host.def("batchControl", 2, [](Value, std::span<const Value> a) -> Value {
        if (a.size() < 2 || !ev::isObject(a[0]) || !ev::isObject(a[1])) {
            return ev::throwTypeError("__host.batchControl(clients, argvs)");
        }
        ev::Persistent clientsArr(a[0]);
        ev::Persistent argvsArr(a[1]);
        const uint32_t n = std::min(jsArrayLen(clientsArr.get()), jsArrayLen(argvsArr.get()));
        std::vector<HostControlClient*> ptrs(n, nullptr);
        std::vector<bool> sent(n, false);
        // Phase A: pipeline writes across all open brolink sockets concurrently.
        for (uint32_t i = 0; i < n; ++i) {
            ev::Persistent cv(ev::getElement(clientsArr.get(), i));
            ev::Persistent av(ev::getElement(argvsArr.get(), i));
            HostControlClient* c = unwrapControlClient(cv.get());
            if (!c || !c->stream) continue;
            auto argv = jsArrayToArgv(av.get());
            if (sendControlReq(*c, argv)) {
                ptrs[i] = c;
                sent[i] = true;
            } else {
                c->stream.reset();
            }
        }
        // Phase B: collect replies in order.
        ev::Persistent out(ev::makeArray(n));
        for (uint32_t i = 0; i < n; ++i) {
            std::string reply, err;
            if (sent[i] && ptrs[i] && recvControlReply(*ptrs[i], reply, err)) {
                ev::Persistent s(ev::fromUtf8(reply));
                out.set(ev::setElement(out.get(), i, s.get()));
            } else {
                ev::Persistent s(ev::fromUtf8(""));
                out.set(ev::setElement(out.get(), i, s.get()));
            }
        }
        return out.get();
    });

    host.def("visionProbe", 3, [](Value self, std::span<const Value> a) -> Value {
        return invokeVisionProbe(self, a);
    });

    host.def("engineResolvedAtInstall", 0, [](Value, std::span<const Value>) {
        return ev::fromBool(true);
    });

    // The hang watchdog in a headless run (windowed runs start it
    // themselves, engine/hang_watchdog.h): startHangWatchdog(reportMs,
    // exitMs), exitMs 0 never exiting.
    host.def("startHangWatchdog", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("__host: no Engine for this realm");
        engine::HangLimits limits;
        if (a.size() > 0) limits.reportMs = static_cast<int>(ev::toDouble(a[0]));
        if (a.size() > 1) limits.exitMs = static_cast<int>(ev::toDouble(a[1]));
        engine::startHangWatchdog([eng] { return eng->vulkanContext(); }, limits);
        return ev::undefined();
    });
    host.def("stopHangWatchdog", 0, [](Value, std::span<const Value>) -> Value {
        engine::stopHangWatchdog();
        return ev::undefined();
    });
    host.def("hangReports", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(engine::hangReportCount()));
    });
    // What the GPU breadcrumbs say now (render/gpu_breadcrumbs.h); "" with none.
    host.def("gpuBreadcrumbs", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(render::gpuBreadcrumbsWhere());
    });

    host.def("createCanvas", 3, [](Value, std::span<const Value> a) {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("__host: no Engine for this realm");
        auto* doc = eng->document();
        if (!doc) return ev::throwError("__host: no document");
        auto* parent = doc->body() ? doc->body() : doc->documentElement();
        if (!parent) return ev::throwError("__host: document has no body");

        std::string id = a.size() >= 1 && ev::isString(a[0]) ? ev::toUtf8(a[0]) : "";
        int32_t w = a.size() >= 2 && ev::isNumber(a[1]) ? satCast<int32_t>(ev::toDouble(a[1])) : 128;
        int32_t h = a.size() >= 3 && ev::isNumber(a[2]) ? satCast<int32_t>(ev::toDouble(a[2])) : 128;

        auto* canvas = doc->createElement("canvas");
        if (!canvas) return ev::throwError("__host: createElement failed");
        if (!id.empty()) canvas->setAttribute("id", id);
        canvas->setAttribute("width", std::to_string(w));
        canvas->setAttribute("height", std::to_string(h));
        canvas->style().setProperty("width", std::to_string(w) + "px");
        canvas->style().setProperty("height", std::to_string(h) + "px");
        canvas->style().setProperty("display", "block");

        parent->appendChild(canvas);
        return hostElementValue(canvas);
    });

    // Animated images (render/animated_image.h): how many are alive, how
    // many wait for a repaint, frames painted / decoded, repaints fired;
    // `element` (an <img>) adds the frame it shows.
    host.def("imageAnimations", 1, [](Value, std::span<const Value> a) -> Value {
        const render::ImageAnimationStats s = render::imageAnimationStats();
        int frame = -1, frames = 0;
        bool cachesAll = false;
        if (!a.empty()) {
            if (auto* el = hostElementOf(a[0])) {
                if (auto req = el->imageRequest(); req && req->ready() && req->image()->animation) {
                    const auto& anim = req->image()->animation;
                    frame = anim->currentIndex();
                    frames = anim->frameCount();
                    cachesAll = anim->cachesAll();
                }
            }
        }
        ObjectBuilder o;
        o.set("live", ev::fromDouble(double(s.live)));
        o.set("scheduled", ev::fromDouble(double(s.scheduled)));
        o.set("paints", ev::fromDouble(double(s.paints)));
        o.set("framesDecoded", ev::fromDouble(double(s.framesDecoded)));
        o.set("repaints", ev::fromDouble(double(s.repaints)));
        o.set("nextDueInMs", ev::fromDouble(render::nextImageAnimationDueMs() - render::imageAnimationClock()));
        o.set("frame", ev::fromDouble(frame));
        o.set("frameCount", ev::fromDouble(frames));
        o.set("cachesAll", ev::fromBool(cachesAll));
        return o.get();
    });
    // The per-animation frame budget in MB (32 by default), for decodes
    // that start after the call.
    host.def("setImageAnimationBudgetMB", 1, [](Value, std::span<const Value> a) -> Value {
        if (!a.empty() && ev::isNumber(a[0]))
            render::setAnimationBudgetBytes(static_cast<size_t>(std::max(0.0, ev::toDouble(a[0])) * 1048576.0));
        return ev::undefined();
    });

    host.def("sceneContextCount", 0, [](Value, std::span<const Value>) {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("__host: no Engine for this realm");
        return ev::fromDouble(static_cast<double>(eng->sceneContextCount()));
    });

    host.def("sceneContext", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::throwTypeError("__host.sceneContext(canvas)");
        auto* el = hostElementOf(a[0]);
        if (!el) return ev::throwTypeError("__host.sceneContext: not an Element");
        auto* eng = hostEngine();
        if (!eng) return ev::null();
        scene::SceneGraph* sg = eng->createSceneContext(el);
        if (!sg) return ev::null();
        return createSceneGraphValue(sg, el);
    });

    // The time slice of the appviews that start after the call; without a
    // number, the usual one again.
    host.def("setAppViewSliceMs", 1, [](Value, std::span<const Value> a) -> Value {
        setAppViewSliceMs(!a.empty() && ev::isNumber(a[0]) ? ev::toDouble(a[0]) : 0.0);
        return ev::undefined();
    });

    // How often the page thread has let the OS in (util/page_pump.h).
    host.def("pagePumps", 0, [](Value, std::span<const Value>) {
        return ev::fromDouble(static_cast<double>(util::pagePumpCount()));
    });

    // How many event handler attribute texts are compiled (eval_jit.h).
    host.def("handlerTexts", 0, [](Value, std::span<const Value>) {
        return ev::fromDouble(static_cast<double>(compiledHandlerTexts()));
    });

    // Freed DOM subtrees waiting to be destroyed, over every document the
    // engine runs (Engine::pendingDocumentFrees).
    host.def("pendingDocumentFrees", 0, [](Value, std::span<const Value>) {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("__host: no Engine for this realm");
        return ev::fromDouble(static_cast<double>(eng->pendingDocumentFrees()));
    });

    host.def("sceneLink", 1, [](Value, std::span<const Value> a) {
        if (a.empty()) return ev::throwTypeError("__host.sceneLink(canvas)");
        auto* el = hostElementOf(a[0]);
        if (!el) return ev::throwTypeError("__host.sceneLink: not an Element");

        ObjectBuilder out;
        out.set("graph", ev::fromBool(el->sceneGraph() != nullptr));
        out.set("layer", ev::fromBool(el->sceneLayerReady()));
        return out.get();
    });

    // The scene's GPU upload counters (scene/gpu_upload_stats.h), process-wide
    // and monotonic: a test diffs two reads.
    host.def("sceneUploadStats", 0, [](Value, std::span<const Value>) {
        ObjectBuilder out;
        auto& s = scene::gpuUploadStats();
        out.set("meshUploads", ev::fromDouble(double(s.meshUploads.load())));
        out.set("meshBytes", ev::fromDouble(double(s.meshBytes.load())));
        out.set("textureUploads", ev::fromDouble(double(s.textureUploads.load())));
        out.set("textureBytes", ev::fromDouble(double(s.textureBytes.load())));
        out.set("sceneContexts", ev::fromDouble(double(hostEngine() ? hostEngine()->sceneContextCount() : 0)));
        return out.get();
    });

    host.def("hasJsListener", 2, [](Value, std::span<const Value> a) {
        if (a.size() < 2) return ev::throwTypeError("__host.hasJsListener(element, type)");
        auto* el = hostElementOf(a[0]);
        if (!el) return ev::throwTypeError("__host.hasJsListener: not an Element");
        std::string type = ev::toUtf8(a[1]);
        return ev::fromBool(el->hasJsListener(type));
    });

    host.def("addWindowListener", 3, [](Value, std::span<const Value> a) {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("__host: no Engine for this realm");
        if (a.size() < 2 || !ev::isString(a[0]) || !ev::isString(a[1])) {
            return ev::throwTypeError("__host.addWindowListener: type and tag must be strings");
        }
        std::string type = ev::toUtf8(a[0]);
        std::string tag = ev::toUtf8(a[1]);
        ListenerBehaviour behaviour;
        auto opts = readOptions(a.size() >= 3 ? a[2] : ev::undefined(), &behaviour);

        auto handle = eng->addWindowEventListener(type, makeLoggingListener(std::move(tag), behaviour), opts);
        if (!handle) return ev::throwError("__host: addWindowEventListener failed");
        return ev::fromDouble(static_cast<double>(handle.id));
    });

    host.def("removeWindowListener", 1, [](Value, std::span<const Value> a) {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("__host: no Engine for this realm");
        uint64_t id = a.empty() ? 0 : satCast<uint64_t>(ev::toDouble(a[0]));
        return ev::fromBool(eng->removeWindowEventListener(dom::ListenerHandle{id}));
    });

    host.def("addElementListener", 4, [](Value, std::span<const Value> a) {
        if (a.size() < 3) return ev::throwTypeError("__host.addElementListener(el, type, tag, opts)");
        auto* el = hostElementOf(a[0]);
        if (!el) return ev::throwTypeError("__host.addElementListener: not an Element");
        if (!ev::isString(a[1]) || !ev::isString(a[2])) {
            return ev::throwTypeError("__host.addElementListener: type and tag must be strings");
        }
        std::string type = ev::toUtf8(a[1]);
        std::string tag = ev::toUtf8(a[2]);
        ListenerBehaviour behaviour;
        auto opts = readOptions(a.size() >= 4 ? a[3] : ev::undefined(), &behaviour);

        auto handle = el->addEventListener(type, makeLoggingListener(std::move(tag), behaviour), opts);
        if (!handle) return ev::throwError("__host: addEventListener failed");
        return ev::fromDouble(static_cast<double>(handle.id));
    });

    host.def("removeElementListener", 2, [](Value, std::span<const Value> a) {
        if (a.size() < 2) return ev::throwTypeError("__host.removeElementListener(el, id)");
        auto* el = hostElementOf(a[0]);
        if (!el) return ev::throwTypeError("__host.removeElementListener: not an Element");
        uint64_t id = satCast<uint64_t>(ev::toDouble(a[1]));
        return ev::fromBool(el->removeEventListener(dom::ListenerHandle{id}));
    });

    host.def("note", 1, [](Value, std::span<const Value> a) {
        if (!a.empty() && ev::isString(a[0])) {
            hooksState().callLog.push_back(ev::toUtf8(a[0]));
        }
        return ev::undefined();
    });

    host.def("log", 0, [](Value, std::span<const Value>) {
        ev::Persistent arr(ev::parseJson("[]").value);
        const auto& callLog = hooksState().callLog;
        for (size_t i = 0; i < callLog.size(); ++i) {
            ev::Persistent s(ev::fromUtf8(callLog[i]));
            ev::setElement(arr.get(), static_cast<uint32_t>(i), s.get());
        }
        return arr.get();
    });

    host.def("clearLog", 0, [](Value, std::span<const Value>) {
        auto& st = hooksState();
        st.callLog.clear();
        st.lastEvent = SeenEvent{};
        return ev::undefined();
    });

    host.def("lastEvent", 0, [](Value, std::span<const Value>) {
        const auto& lastEvent = hooksState().lastEvent;
        if (!lastEvent.any) return ev::null();
        ObjectBuilder o;
        o.set("type", ev::fromUtf8(lastEvent.type));
        o.set("target", ev::fromUtf8(lastEvent.targetTag));
        o.set("currentTarget", ev::fromUtf8(lastEvent.currentTargetTag));
        o.set("eventPhase", ev::fromDouble(lastEvent.eventPhase));
        o.set("bubbles", ev::fromBool(lastEvent.bubbles));
        o.set("cancelable", ev::fromBool(lastEvent.cancelable));
        o.set("isTrusted", ev::fromBool(lastEvent.isTrusted));
        o.set("defaultPrevented", ev::fromBool(lastEvent.defaultPrevented));
        o.set("clientX", ev::fromDouble(lastEvent.clientX));
        o.set("clientY", ev::fromDouble(lastEvent.clientY));
        o.set("key", ev::fromUtf8(lastEvent.key));
        return o.get();
    });

    // The detached-tree sweep's outstanding work now, collections included
    // (host_node_sweep.h). It clears the kept-objects list a microtask
    // checkpoint would, so a WeakRef the calling job made may read back empty.
    host.def("domSweep", 0, [](Value, std::span<const Value>) {
        hostDomSweepNow();
        return ev::undefined();
    });

    // Collects twice: what the latest code still held in a register or a
    // stack slot when the first began (the last object it made) survives
    // that one, and a test asking for everything unreferenced to go means it.
    host.def("gc", 0, [](Value, std::span<const Value>) {
        for (int pass = 0; pass < 2; ++pass) {
            ev::collectGarbage();
            ev::drainFinalizers();
        }
        if (auto* compute = engineCompute()) compute->reclaim();
        return ev::undefined();
    });

    // The process's memory by where it lives: committed regions by kind, the
    // CRT heaps' busy and free bytes, and what sits outside every heap
    // (host_mem_probe.cpp). `true` adds a size histogram of the busy blocks.
    host.def("memory", 1, [](Value, std::span<const Value> a) {
        return hostMemoryBreakdown(!a.empty() && ev::toBool(a[0]));
    });

    // Real elapsed milliseconds, where performance.now() is the simulated
    // clock advanceTime drives: what a probe times a frame's work with.
    host.def("wallMs", 0, [](Value, std::span<const Value>) {
        using namespace std::chrono;
        return ev::fromDouble(
            duration<double, std::milli>(steady_clock::now().time_since_epoch()).count());
    });

    // The structured clone a postMessage crosses as (host_worker_msg.cpp),
    // both halves in this realm and timed apart: {serializeMs, deserializeMs,
    // bytes, value}. What tests/workers/test_clone_bench.js measures.
    host.def("cloneBench", 2, [](Value, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::throwTypeError("__host.cloneBench(value, transfer?)");
        using clock = std::chrono::steady_clock;
        std::vector<ev::Persistent> transfers = collectTransferList(a);
        Message msg;
        const std::vector<Value> transferVals = currentValues(transfers);
        const auto t0 = clock::now();
        if (!serializeMessage(a[0], transferVals, msg)) return ev::undefined();
        const auto t1 = clock::now();
        ev::Persistent out(deserializeMessage(msg));
        const auto t2 = clock::now();
        ObjectBuilder res;
        res.set("serializeMs", ev::fromDouble(std::chrono::duration<double, std::milli>(t1 - t0).count()));
        res.set("deserializeMs", ev::fromDouble(std::chrono::duration<double, std::milli>(t2 - t1).count()));
        res.set("bytes", ev::fromDouble(static_cast<double>(msg.data.size())));
        res.set("value", out.get());
        return res.get();
    });

    // __host.audioMasterGain(): the output's master gain as the engine set it
    // (volume, mute, the background volume), starting the audio engine.
    host.def("audioMasterGain", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        auto* ae = eng ? eng->audioEngine() : nullptr;
        return ev::fromDouble(ae ? ae->masterGain() : -1.0);
    });

    // __host.setPower({state, percent} | null): a battery for the engine
    // instead of the machine's (native_dunder_power.cpp).
    host.def("setPower", 1, &hostSetPowerFn);

    // __host.setUserIdle(ms, locked): the user IdleDetector watches
    // (host_presence.h). screenHeldAwake(): whether a wake lock is held.
    host.def("setUserIdle", 2, [](Value, std::span<const Value> a) -> Value {
        setPretendUser({numAt(a, 0), boolAt(a, 1)});
        return ev::undefined();
    });
    host.def("screenHeldAwake", 0,
             [](Value, std::span<const Value>) -> Value { return ev::fromBool(screenHeldAwake()); });
    // The app's badge: null for none, 'dot', or the count.
    host.def("appBadge", 0, [](Value, std::span<const Value>) -> Value {
        const platform::desktop::Badge badge = platform::desktop::currentBadge();
        if (!badge.shown) return ev::null();
        return badge.count ? ev::fromDouble(static_cast<double>(*badge.count)) : ev::fromUtf8("dot");
    });

    {
        ev::Persistent win(ev::createObject());
        installWindowTestHooks(win.get());
        host.set("window", win.get());
    }

    ev::registerGlobal("__host", host.get());
}

} // namespace bro::bronze_host
