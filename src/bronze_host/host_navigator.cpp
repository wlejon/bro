// `navigator`: the base object dom_gamepad.cpp builds (userAgent, platform,
// language, getGamepads), plus the two members that are not about input —
// `clipboard` over the platform clipboard and `getBattery()` over the platform's
// power query. Registered as a host global AND set on globalThis, like the
// other roots, so a compiled read and a dynamic one find the same object.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"
#include "engine/engine.h"
#include "engine/locale_prefs.h"
#include "platform/clipboard.h"
#include "platform/system_info.h"

#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace bro::bronze_host {

namespace {

Value makeClipboardValue() {
    ObjectBuilder clip;
    clip.def("__read", 0, [](Value, std::span<const Value>) {
        return ev::fromUtf8(bro::platform::getClipboardText());
    });
    clip.def("__write", 1, [](Value, std::span<const Value> a) {
        Value textV = argAt(a, 0);
        std::string text = (!ev::isObject(textV) && !ev::isUndefined(textV)) ? ev::toUtf8(textV) : "";
        bool ok = bro::platform::setClipboardText(text);
        return ev::fromBool(ok);
    });
    // __writeItems(types, buffers): every representation of one
    // ClipboardItem in one write (js/clipboard.js builds write() on it).
    clip.def("__writeItems", 2, [](Value, std::span<const Value> a) {
        const ev::Persistent types(argAt(a, 0));
        const ev::Persistent buffers(argAt(a, 1));
        std::vector<bro::platform::ClipboardData> items;
        if (ev::isObject(types.get()) && ev::isObject(buffers.get())) {
            const uint32_t n = static_cast<uint32_t>(
                ev::toDouble(ev::getProperty(types.get(), "length")));
            for (uint32_t i = 0; i < n; ++i) {
                bro::platform::ClipboardData d;
                d.mimeType = ev::toUtf8(ev::getElement(types.get(), i));
                Value buf = ev::getElement(buffers.get(), i);
                const uint8_t* data = nullptr;
                size_t len = 0, elem = 1;
                if (bufferBytes(buf, &data, &len, &elem) && data) d.bytes.assign(data, data + len);
                items.push_back(std::move(d));
            }
        }
        return ev::fromBool(bro::platform::clipboard().setData(items));
    });
    // __readItems(): [type, ArrayBuffer, ...] — the text, and the image as
    // PNG whatever format the OS holds it in.
    clip.def("__readItems", 0, [](Value, std::span<const Value>) {
        std::vector<bro::platform::ClipboardData> items;
        bool ok = true;
        std::string text = bro::platform::getClipboardText(&ok);
        if (!text.empty()) items.push_back({"text/plain", std::vector<uint8_t>(text.begin(), text.end())});
        if (auto png = bro::platform::getClipboardImagePng()) items.push_back({"image/png", std::move(*png)});
        return hostArrayOf(items.size() * 2, [&items](size_t i) -> Value {
            const auto& it = items[i / 2];
            if (i % 2 == 0) return ev::fromUtf8(it.mimeType);
            return ev::createArrayBuffer(std::span<const uint8_t>(it.bytes.data(), it.bytes.size()));
        });
    });
    // __readType(mime): the raw bytes the clipboard offers under one MIME
    // type (no conversion; "image/bmp" is CF_DIB on Windows), or null. A
    // diagnostic, for checking what another app would paste.
    clip.def("__readType", 1, [](Value, std::span<const Value> a) {
        const std::string mime = ev::toUtf8(argAt(a, 0));
        auto bytes = bro::platform::clipboard().getData(mime);
        if (!bytes) return ev::null();
        return ev::createArrayBuffer(std::span<const uint8_t>(bytes->data(), bytes->size()));
    });
    clip.def("readText", 0, [](Value, std::span<const Value>) {
        ev::Persistent p(ev::createPromise());
        ev::Persistent text(ev::fromUtf8(bro::platform::getClipboardText()));
        ev::resolvePromise(p.get(), text.get());
        return p.get();
    });
    clip.def("writeText", 1, [](Value, std::span<const Value> a) {
        Value textV = argAt(a, 0);
        std::string text = (!ev::isObject(textV) && !ev::isUndefined(textV)) ? ev::toUtf8(textV) : "";
        bool ok = bro::platform::setClipboardText(text);
        ev::Persistent promise(ev::createPromise());
        if (ok) {
            ev::resolvePromise(promise.get(), ev::undefined());
        } else {
            ev::Persistent msg(ev::fromUtf8("clipboard write failed"));
            ev::Persistent ctor(ev::globalValue("Error").value);
            Value m = msg.get();
            ev::CallResult err = ev::construct(ctor.get(), std::span<const Value>(&m, 1));
            ev::Persistent errP(err.value);
            ev::rejectPromise(promise.get(), errP.get());
        }
        return promise.get();
    });
    return clip.get();
}

// navigator.getBattery() — a Promise of a BatteryManager-shaped SNAPSHOT over
// platform::SystemInfo::power(). Snapshot-on-call: call again for fresh values; there are
// no change events, so the listener methods are present but inert and the
// `on*change` slots are null. A desktop without a battery reports the web's
// convention — charging, full, forever — and headless always reports that
// shape, so a test can assert exact values.
Value batterySnapshot() {
    const double inf = std::numeric_limits<double>::infinity();
    bool charging = true;
    double chargingTime = 0.0;     // seconds; 0 = full or no battery
    double dischargingTime = inf;  // seconds until empty
    double level = 1.0;            // 0.0 .. 1.0

    auto* eng = hostEngine();
    const bool headless = !eng || eng->displayMode() == engine::DisplayMode::Headless;
    if (!headless) {
        const platform::PowerInfo power = platform::systemInfo().power();
        const int secs = power.secondsLeft, pct = power.percent;
        switch (power.state) {
            case platform::PowerInfo::State::OnBattery:
                charging = false;
                chargingTime = inf;
                dischargingTime = secs >= 0 ? static_cast<double>(secs) : inf;
                if (pct >= 0) level = pct / 100.0;
                break;
            case platform::PowerInfo::State::Charging:
                // No time-to-full estimate — unknown is Infinity per spec.
                chargingTime = inf;
                if (pct >= 0) level = pct / 100.0;
                break;
            case platform::PowerInfo::State::Charged:
                if (pct >= 0) level = pct / 100.0;
                break;
            case platform::PowerInfo::State::NoBattery:
            case platform::PowerInfo::State::Unknown:
            default:
                break;  // keep the desktop no-battery shape
        }
    }

    ObjectBuilder b;
    b.set("charging", ev::fromBool(charging));
    b.set("chargingTime", ev::fromDouble(chargingTime));
    b.set("dischargingTime", ev::fromDouble(dischargingTime));
    b.set("level", ev::fromDouble(level));
    // EventTarget veneer so spec-shaped code does not throw; never fires.
    b.def("addEventListener", 2, [](Value, std::span<const Value>) { return ev::undefined(); });
    b.def("removeEventListener", 2, [](Value, std::span<const Value>) { return ev::undefined(); });
    for (const char* slot : {"onchargingchange", "onchargingtimechange",
                             "ondischargingtimechange", "onlevelchange"}) {
        b.set(slot, ev::null());
    }
    return b.get();
}

}  // namespace

void installNavigatorGlobal() {
    ObjectBuilder nav(makeNavigatorValue());
    {
        Value clip = makeClipboardValue();
        nav.set("clipboard", clip);
    }
    // The identity fields libraries sniff (brokit's navigator polyfill used to
    // supply them; bro installs its own navigator, so they live here). An
    // embedded runtime has no cookies and no network-status source: a
    // constant `onLine: true` matches what a desktop app expects, and the
    // Gecko-shaped product/productSub/vendor triple is what every browser
    // reports for compatibility.
    {
        unsigned hc = std::thread::hardware_concurrency();
        nav.set("hardwareConcurrency", ev::fromDouble(hc > 0 ? static_cast<double>(hc) : 1.0));
        // The viewer's language and region (engine/locale_prefs.h), read as
        // they are now: a change fires window's languagechange.
        nav.accessor("language", [](Value, std::span<const Value>) -> Value {
            return ev::fromUtf8(engine::viewerLocale()->tag);
        });
        nav.accessor("languages", [](Value, std::span<const Value>) -> Value {
            auto loc = engine::viewerLocale();
            return hostArrayOf(loc->languages.size(), [&loc](size_t i) { return ev::fromUtf8(loc->languages[i]); });
        });
        nav.set("onLine", ev::fromBool(true));
        nav.set("cookieEnabled", ev::fromBool(false));
        nav.set("product", ev::fromUtf8("Gecko"));
        nav.set("productSub", ev::fromUtf8("20030107"));
        nav.set("vendor", ev::fromUtf8(""));
        nav.set("vendorSub", ev::fromUtf8(""));
        nav.set("appCodeName", ev::fromUtf8("Mozilla"));
        nav.set("appName", ev::fromUtf8("Netscape"));
        // HTML NavigatorID: "5.0 (" and more for any engine but Gecko's
        // "4.0"; howler.js matches its version out of it.
        nav.set("appVersion", ev::fromUtf8("5.0 (Bro/1.0)"));
        nav.set("doNotTrack", ev::null());
        nav.set("pdfViewerEnabled", ev::fromBool(false));
        nav.set("webdriver", ev::fromBool(false));
        // No capture devices are exposed through the web API (bro.mic /
        // bro.listen own audio input); `mediaDevices` is present so a feature
        // probe reads an object, and its enumerators answer empty/rejected.
        ObjectBuilder md;
        md.def("enumerateDevices", 0, [](Value, std::span<const Value>) {
            ev::Persistent p(ev::createPromise());
            ev::Persistent list(hostArrayOf(0, [](size_t) { return ev::undefined(); }));
            ev::resolvePromise(p.get(), list.get());
            return p.get();
        });
        // broaudio's installAudio installs the real getUserMedia as the
        // global `__nativeGetUserMedia`, and also over this one when the
        // navigator already exists. Looking the global up per call makes
        // the result the same whichever of the two installs ran first.
        md.def("getUserMedia", 1, [](Value, std::span<const Value> a) {
            ensureAudioApi();
            ev::GlobalValue native = ev::globalValue("__nativeGetUserMedia");
            if (native.found && ev::isFunction(native.value)) {
                ev::Persistent fn(native.value);
                ev::Persistent constraints(a.empty() ? ev::undefined() : a[0]);
                Value arg = constraints.get();
                ev::CallResult r = ev::call(fn.get(), ev::undefined(),
                                            std::span<const Value>(&arg, 1));
                if (!r.thrown) return r.value;
                ev::Persistent reason(r.value);
                ev::Persistent p(ev::createPromise());
                ev::rejectPromise(p.get(), reason.get());
                return p.get();
            }
            ev::Persistent p(ev::createPromise());
            ev::Persistent msg(ev::fromUtf8("NotSupportedError: getUserMedia is not available; use bro.mic"));
            ev::Persistent ctor(ev::globalValue("Error").value);
            Value m = msg.get();
            ev::CallResult err = ev::construct(ctor.get(), std::span<const Value>(&m, 1));
            ev::Persistent errP(err.value);
            ev::rejectPromise(p.get(), errP.get());
            return p.get();
        });
        md.def("getSupportedConstraints", 0, [](Value, std::span<const Value>) {
            return ev::createObject();
        });
        md.def("addEventListener", 2, [](Value, std::span<const Value>) { return ev::undefined(); });
        md.def("removeEventListener", 2, [](Value, std::span<const Value>) { return ev::undefined(); });
        nav.set("mediaDevices", md.get());
    }
    nav.def("getBattery", 0, [](Value, std::span<const Value>) {
        ev::Persistent snapshot(batterySnapshot());
        ev::Persistent p(ev::createPromise());
        ev::resolvePromise(p.get(), snapshot.get());
        return p.get();
    });

    registerHostGlobal("navigator", nav.get(), ev::GlobalKind::Readonly);
    // window.clientInformation, [Replaceable]: navigator by its old name.
    registerHostGlobal("clientInformation", ev::globalValue("navigator").value);
}

}  // namespace bro::bronze_host
