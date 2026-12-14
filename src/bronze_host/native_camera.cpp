// `bro.camera` (docs/camera-api.js) — live webcam capture (SDL3 SDL_Camera)
// plus virtual/open-dataset frame feed (`live: false` + `feed(rgba, w, h, tsMs)`).

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "platform/camera.h"

#include "embed/embed_bind.h"

#include <cstring>
#include <memory>

namespace bro::bronze_host {

namespace {

struct CameraHostState {
    std::unique_ptr<platform::CameraCapture> capture;
    ev::Persistent onFrame;
    uint64_t lastDeliveredIndex = 0;
    bool pumpInstalled = false;
};

CameraHostState& cameraState() {
    static CameraHostState s;
    return s;
}

Value makeFrameObject(const platform::CameraFrame& f) {
    ev::ObjectBuilder o;
    o.set("index", ev::fromDouble(static_cast<double>(f.index)));
    o.set("width", ev::fromDouble(static_cast<double>(f.width)));
    o.set("height", ev::fromDouble(static_cast<double>(f.height)));
    o.set("timestampMs", ev::fromDouble(f.timestampMs));
    Value arr = ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(f.rgba.size()));
    if (!f.rgba.empty()) {
        ev::fillTypedArray(arr, std::span<const uint8_t>(f.rgba.data(), f.rgba.size()));
    }
    o.set("data", arr);
    return o.get();
}

void deliverLatestIfNew() {
    auto& st = cameraState();
    if (!st.capture || !st.capture->isActive() || !st.capture->hasFrame()) return;
    if (st.capture->latestFrameIndex() == st.lastDeliveredIndex) return;
    st.lastDeliveredIndex = st.capture->latestFrameIndex();
    if (!ev::isFunction(st.onFrame.get())) return;
    Value frameObj = makeFrameObject(st.capture->latestFrame());
    ev::call(st.onFrame.get(), ev::undefined(), std::span<const Value>(&frameObj, 1));
}

void pumpCamera() {
    auto& st = cameraState();
    if (!st.capture || !st.capture->isActive()) return;
    if (st.capture->poll()) {
        deliverLatestIfNew();
    }
}

void stopCamera() {
    auto& st = cameraState();
    if (st.capture) st.capture->stop();
    st.onFrame.set(ev::undefined());
    st.lastDeliveredIndex = 0;
}

} // namespace

void installCameraApi(Value broRoot) {
    ev::Persistent root(broRoot);
    Value camObj = ev::getProperty(root.get(), "camera");
    if (!ev::isObject(camObj)) return;

    auto& st = cameraState();
    if (!st.capture) st.capture = std::make_unique<platform::CameraCapture>();
    if (auto* eng = hostEngine(); eng && !st.pumpInstalled) {
        st.pumpInstalled = true;
        eng->addFramePump([] { pumpCamera(); });
        eng->addShutdownHook([] {
            stopCamera();
            cameraState().capture.reset();
            cameraState().pumpInstalled = false;
        });
    }

    ev::ObjectBuilder cam(camObj);
    cam.set("available", ev::fromBool(platform::CameraCapture::available()));

    cam.def("devices", 0, [](Value, std::span<const Value>) -> Value {
        auto devs = platform::CameraCapture::enumerateDevices();
        Value arr = ev::makeArray();
        ev::Persistent arrP(arr);
        for (size_t i = 0; i < devs.size(); ++i) {
            ev::ObjectBuilder o;
            o.set("id", ev::fromDouble(static_cast<double>(devs[i].id)));
            o.set("name", ev::fromUtf8(devs[i].name));
            o.set("position", ev::fromUtf8(devs[i].position));
            ev::setElement(arrP.get(), static_cast<uint32_t>(i), o.get());
        }
        return arrP.get();
    });

    cam.def("start", 1, [](Value, std::span<const Value> a) -> Value {
        auto& s = cameraState();
        if (!s.capture) s.capture = std::make_unique<platform::CameraCapture>();
        platform::CameraConfig cfg;
        ev::Persistent onFrameCb;
        if (!a.empty() && ev::isObject(a[0])) {
            const Value& opt = a[0];
            Value v = ev::getProperty(opt, "live");
            if (ev::isBool(v)) cfg.live = ev::toBool(v);
            v = ev::getProperty(opt, "deviceId");
            if (ev::isNumber(v)) cfg.deviceId = static_cast<uint32_t>(ev::toDouble(v));
            v = ev::getProperty(opt, "width");
            if (ev::isNumber(v)) cfg.width = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opt, "height");
            if (ev::isNumber(v)) cfg.height = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opt, "fps");
            if (ev::isNumber(v)) cfg.fps = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opt, "onFrame");
            if (ev::isFunction(v)) onFrameCb.set(v);
        }
        std::string err;
        if (!s.capture->start(cfg, &err)) {
            return ev::throwError(("bro.camera.start: " + err).c_str());
        }
        s.onFrame.set(onFrameCb.get());
        s.lastDeliveredIndex = 0;
        return ev::fromBool(true);
    });

    cam.def("stop", 0, [](Value, std::span<const Value>) -> Value {
        stopCamera();
        return ev::undefined();
    });

    cam.def("isActive", 0, [](Value, std::span<const Value>) -> Value {
        auto& s = cameraState();
        return ev::fromBool(s.capture && s.capture->isActive());
    });

    cam.def("feed", 4, [](Value, std::span<const Value> a) -> Value {
        auto& s = cameraState();
        if (!s.capture || !s.capture->isActive()) {
            return ev::throwError("bro.camera.feed: camera not started");
        }
        if (a.size() < 3) {
            return ev::throwTypeError("bro.camera.feed: expected (rgba, width, height, [timestampMs])");
        }
        ev::TypedArrayInfo info = ev::typedArrayInfo(a[0]);
        if (!info || (info.elementKind != ev::elements::Uint8 && info.elementKind != ev::elements::Uint8Clamped)) {
            return ev::throwTypeError("bro.camera.feed: first argument must be Uint8Array or Uint8ClampedArray");
        }
        int w = static_cast<int>(ev::toDouble(a[1]));
        int h = static_cast<int>(ev::toDouble(a[2]));
        double ts = a.size() >= 4 && ev::isNumber(a[3]) ? ev::toDouble(a[3]) : 0.0;
        if (w <= 0 || h <= 0 || info.byteLength < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) {
            return ev::throwRangeError("bro.camera.feed: buffer smaller than width * height * 4");
        }
        if (!s.capture->feed(info.data, w, h, ts)) {
            return ev::throwError("bro.camera.feed: cannot feed while live hardware camera is active");
        }
        deliverLatestIfNew();
        return ev::fromBool(true);
    });

    cam.def("latestFrame", 0, [](Value, std::span<const Value>) -> Value {
        auto& s = cameraState();
        if (!s.capture || !s.capture->isActive() || !s.capture->hasFrame()) return ev::null();
        return makeFrameObject(s.capture->latestFrame());
    });

    cam.def("stats", 0, [](Value, std::span<const Value>) -> Value {
        auto& s = cameraState();
        if (!s.capture) return ev::null();
        auto st = s.capture->stats();
        ev::ObjectBuilder o;
        o.set("framesDelivered", ev::fromDouble(static_cast<double>(st.framesDelivered)));
        o.set("framesDropped", ev::fromDouble(static_cast<double>(st.framesDropped)));
        o.set("width", ev::fromDouble(static_cast<double>(st.width)));
        o.set("height", ev::fromDouble(static_cast<double>(st.height)));
        o.set("live", ev::fromBool(st.live));
        o.set("active", ev::fromBool(st.active));
        o.set("deviceName", ev::fromUtf8(st.deviceName));
        return o.get();
    });
}

} // namespace bro::bronze_host
