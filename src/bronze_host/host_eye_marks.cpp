// bro.eye.marks(frame?, { marks, ... }): a view's declared marks checked
// against the frame's pixels (eye/eye_marks.h).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_eye_creative.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "engine/engine.h"
#include "eye/eye_marks.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host::eye_detail {

bool extractImage(Value v, eye::EyeImage& out, bool allowLiveCapture, std::string& err);

using namespace bro::eye;

namespace {

double num(Value obj, const char* key, double def) {
    if (!ev::isObject(obj)) return def;
    Value v = ev::getProperty(obj, key);
    return (v.isNumber() && std::isfinite(v.asNumber())) ? v.asNumber() : def;
}

std::string str(Value obj, const char* key) {
    if (!ev::isObject(obj)) return {};
    Value v = ev::getProperty(obj, key);
    return ev::isString(v) ? ev::toUtf8(v) : std::string{};
}

bool parseHex(const std::string& s, uint8_t& r, uint8_t& g, uint8_t& b) {
    if (s.empty() || s[0] != '#') return false;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    if (s.size() == 7) {
        int v[6];
        for (int i = 0; i < 6; ++i) if ((v[i] = hex(s[1 + i])) < 0) return false;
        r = static_cast<uint8_t>(v[0] * 16 + v[1]); g = static_cast<uint8_t>(v[2] * 16 + v[3]); b = static_cast<uint8_t>(v[4] * 16 + v[5]);
        return true;
    }
    if (s.size() == 4) {
        int v[3];
        for (int i = 0; i < 3; ++i) if ((v[i] = hex(s[1 + i])) < 0) return false;
        r = static_cast<uint8_t>(v[0] * 17); g = static_cast<uint8_t>(v[1] * 17); b = static_cast<uint8_t>(v[2] * 17);
        return true;
    }
    return false;
}

}  // namespace

Value jsEyeMarks(Value, std::span<const Value> a) {
    const Value frameVal = a.size() > 0 ? a[0] : ev::undefined();
    const Value optsVal = a.size() > 1 ? a[1] : ev::undefined();
    if (!ev::isObject(optsVal)) return ev::throwTypeError("bro.eye.marks(frame, { marks }) requires options with a marks array");
    ev::Persistent opts(optsVal);

    EyeImage img;
    std::string err;
    if (!extractImage(frameVal, img, /*allowLiveCapture=*/true, err)) return ev::throwTypeError("bro.eye.marks: " + err);

    EyeMarksOptions mo;
    // A live frame is in device px; marks are in CSS px.
    double defScale = 1.0;
    if ((ev::isUndefined(frameVal) || ev::isNull(frameVal)) && hostEngine()) {
        defScale = static_cast<double>(img.width) / std::max(1, hostEngine()->viewportWidth());
    }
    mo.scale = num(opts.get(), "scale", defScale);
    mo.colorTolerance = num(opts.get(), "colorTolerance", mo.colorTolerance);
    mo.minAreaPx = num(opts.get(), "minAreaPx", mo.minAreaPx);
    mo.minDeltaE = num(opts.get(), "minDeltaE", mo.minDeltaE);
    mo.ringPx = num(opts.get(), "ringPx", mo.ringPx);
    mo.minExtentPx = num(opts.get(), "minExtentPx", mo.minExtentPx);
    mo.minLabelOverlap = num(opts.get(), "minLabelOverlap", mo.minLabelOverlap);

    Value marksVal = ev::getProperty(opts.get(), "marks");
    if (!ev::isObject(marksVal)) return ev::throwTypeError("bro.eye.marks: opts.marks must be an array");
    ev::Persistent arr(marksVal);
    const double lenD = ev::toDouble(ev::getProperty(arr.get(), "length"));
    const uint32_t n = std::isfinite(lenD) && lenD > 0 ? static_cast<uint32_t>(std::min(lenD, 100000.0)) : 0;
    std::vector<EyeMark> marks;
    marks.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        Value item = ev::getElement(arr.get(), i);
        if (!ev::isObject(item)) continue;
        ev::Persistent it(item);
        EyeMark m;
        m.id = str(it.get(), "id");
        if (m.id.empty()) m.id = std::to_string(i);
        const std::string kind = str(it.get(), "kind");
        if (!kind.empty()) m.kind = kind;
        m.rect = EyeRect{ num(it.get(), "x", 0), num(it.get(), "y", 0), num(it.get(), "w", 0), num(it.get(), "h", 0) };
        m.angleDeg = num(it.get(), "angle", 0);
        m.originX = num(it.get(), "originX", m.rect.x);
        m.originY = num(it.get(), "originY", m.rect.y);
        m.hasColor = parseHex(str(it.get(), "color"), m.r, m.g, m.b);
        marks.push_back(std::move(m));
    }

    const EyeMarksResult r = checkMarks(img.view(), marks, mo);
    ObjectBuilder o;
    o.set("ok", ev::fromBool(r.ok));
    o.set("marks", ev::fromDouble(r.marks));
    o.set("missing", ev::fromDouble(r.missing));
    o.set("invisible", ev::fromDouble(r.invisible));
    o.set("labelClashes", ev::fromDouble(r.labelClashes));
    o.set("scale", ev::fromDouble(mo.scale));
    o.set("results", hostArrayOf(r.results.size(), [&](size_t i) {
        const EyeMarkResult& m = r.results[i];
        ObjectBuilder b;
        b.set("id", ev::fromUtf8(m.id));
        b.set("kind", ev::fromUtf8(m.kind));
        b.set("present", ev::fromBool(m.present));
        b.set("visible", ev::fromBool(m.visible));
        b.set("areaPx", ev::fromDouble(m.areaPx));
        b.set("coverage", ev::fromDouble(m.coverage));
        b.set("deltaE", ev::fromDouble(m.deltaE));
        b.set("extentPx", ev::fromDouble(m.extentPx));
        b.set("clipped", ev::fromBool(m.clipped));
        b.set("overlaps", hostArrayOf(m.overlaps.size(), [&](size_t k) { return ev::fromUtf8(m.overlaps[k]); }));
        return b.get();
    }));
    return o.get();
}

}  // namespace bro::bronze_host::eye_detail
