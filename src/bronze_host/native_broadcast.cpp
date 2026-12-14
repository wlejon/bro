// `bro.broadcast` (docs/broadcast-api.js) — outbound alpha-capable video
// stream publishing for OBS / PipeWire (Linux), with cross-platform fallback.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "platform/broadcast_stream.h"

#include "embed/embed_bind.h"

#include <memory>

namespace bro::bronze_host {

namespace {

struct HostBroadcastStream {
    std::unique_ptr<platform::BroadcastStream> stream;
};

HostClass& broadcastStreamClass() {
    static HostClass cls;
    return cls;
}

HostBroadcastStream* unwrapStream(Value self) {
    return static_cast<HostBroadcastStream*>(broadcastStreamClass().unwrap(self));
}

Value statsToJs(const platform::BroadcastStats& st) {
    ev::ObjectBuilder o;
    o.set("backend", ev::fromUtf8(st.backend));
    o.set("streamName", ev::fromUtf8(st.streamName));
    o.set("active", ev::fromBool(st.active));
    o.set("connected", ev::fromBool(st.connected));
    o.set("nodeId", ev::fromDouble(static_cast<double>(st.nodeId)));
    o.set("framesPublished", ev::fromDouble(static_cast<double>(st.framesPublished)));
    o.set("framesDropped", ev::fromDouble(static_cast<double>(st.framesDropped)));
    o.set("width", ev::fromDouble(static_cast<double>(st.width)));
    o.set("height", ev::fromDouble(static_cast<double>(st.height)));
    return o.get();
}

void ensureBroadcastStreamClass() {
    auto& cls = broadcastStreamClass();
    if (cls.installed()) return;
    cls.install("BroadcastStream", 0, nullptr, [](ObjectBuilder& proto) {
        proto.def("pushFrame", 3, [](Value self, std::span<const Value> a) -> Value {
            auto* h = unwrapStream(self);
            if (!h || !h->stream || !h->stream->isActive()) return ev::fromBool(false);
            if (a.size() < 3) return ev::throwTypeError("pushFrame: expected (rgba, width, height)");
            ev::TypedArrayInfo info = ev::typedArrayInfo(a[0]);
            if (!info || (info.elementKind != ev::elements::Uint8 && info.elementKind != ev::elements::Uint8Clamped)) {
                return ev::throwTypeError("pushFrame: first argument must be Uint8Array or Uint8ClampedArray");
            }
            int w = static_cast<int>(ev::toDouble(a[1]));
            int hgt = static_cast<int>(ev::toDouble(a[2]));
            if (w <= 0 || hgt <= 0 || info.byteLength < static_cast<size_t>(w) * static_cast<size_t>(hgt) * 4) {
                return ev::throwRangeError("pushFrame: buffer smaller than width * height * 4");
            }
            return ev::fromBool(h->stream->pushFrame(info.data, w, hgt));
        });

        proto.def("stats", 0, [](Value self, std::span<const Value>) -> Value {
            auto* h = unwrapStream(self);
            if (!h || !h->stream) return ev::null();
            return statsToJs(h->stream->stats());
        });

        proto.def("close", 0, [](Value self, std::span<const Value>) -> Value {
            auto* h = unwrapStream(self);
            if (h && h->stream) h->stream->stop();
            return ev::undefined();
        });

        proto.accessor("active", [](Value self, std::span<const Value>) -> Value {
            auto* h = unwrapStream(self);
            return ev::fromBool(h && h->stream && h->stream->isActive());
        });
    }, false);
}

} // namespace

void installBroadcastApi(Value broRoot) {
    ev::Persistent root(broRoot);
    Value bObj = ev::getProperty(root.get(), "broadcast");
    if (!ev::isObject(bObj)) return;

    ensureBroadcastStreamClass();

    ev::ObjectBuilder b(bObj);
    b.set("available", ev::fromBool(true));
    b.set("nativeAvailable", ev::fromBool(platform::BroadcastStream::nativeAvailable()));
    b.set("backend", ev::fromUtf8(platform::BroadcastStream::backendName()));

    b.def("createStream", 1, [](Value, std::span<const Value> a) -> Value {
        platform::BroadcastConfig cfg;
        if (!a.empty() && ev::isObject(a[0])) {
            const Value& opt = a[0];
            Value v = ev::getProperty(opt, "name");
            if (ev::isString(v)) cfg.name = ev::toUtf8(v);
            v = ev::getProperty(opt, "width");
            if (ev::isNumber(v)) cfg.width = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opt, "height");
            if (ev::isNumber(v)) cfg.height = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opt, "fps");
            if (ev::isNumber(v)) cfg.fps = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opt, "alpha");
            if (ev::isBool(v)) cfg.alpha = ev::toBool(v);
        }
        auto h = std::make_unique<HostBroadcastStream>();
        h->stream = std::make_unique<platform::BroadcastStream>();
        std::string err;
        if (!h->stream->start(cfg, &err)) {
            return ev::throwError(("bro.broadcast.createStream: " + err).c_str());
        }
        return broadcastStreamClass().createInstance(std::move(h));
    });
}

} // namespace bro::bronze_host
