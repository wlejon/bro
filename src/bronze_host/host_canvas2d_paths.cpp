#include "bronze_host/host_canvas2d_paths.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_canvas_path2d.h"
#include "canvas/canvas_scene.h"

#include <cmath>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

bool parseSingleRadius(Value v, SkVector& out, std::string& err) {
    if (ev::isNumber(v)) {
        double d = ev::toDouble(v);
        if (d < 0.0) {
            err = "Failed to execute 'roundRect': radius must be non-negative";
            return false;
        }
        float f = static_cast<float>(d);
        out.set(f, f);
        return true;
    }
    if (ev::isObject(v)) {
        // `v` is current only until the first getProperty allocates.
        ev::Persistent obj(v);
        Value xv = ev::getProperty(obj.get(), "x");
        double xd = ev::isUndefined(xv) ? 0.0 : ev::toDouble(xv);
        Value yv = ev::getProperty(obj.get(), "y");
        double yd = ev::isUndefined(yv) ? 0.0 : ev::toDouble(yv);
        if (xd < 0.0 || yd < 0.0) {
            err = "Failed to execute 'roundRect': radius must be non-negative";
            return false;
        }
        out.set(static_cast<float>(xd), static_cast<float>(yd));
        return true;
    }
    out.set(0.0f, 0.0f);
    return true;
}

}  // namespace

bool parseRoundRectRadii(Value v, SkVector radii[4], std::string& err) {
    if (ev::isUndefined(v) || ev::isNull(v)) {
        for (int i = 0; i < 4; ++i) radii[i].set(0.0f, 0.0f);
        return true;
    }
    if (ev::isNumber(v)) {
        SkVector r;
        if (!parseSingleRadius(v, r, err)) return false;
        for (int i = 0; i < 4; ++i) radii[i] = r;
        return true;
    }
    if (ev::isObject(v)) {
        // Rooted: the isArray lookup and call, and every element read, may
        // allocate and move `v`.
        ev::Persistent obj(v);
        Value isArrFn = ev::getProperty(ev::globalValue("Array").value, "isArray");
        bool isArr = false;
        if (ev::isFunction(isArrFn)) {
            Value arg = obj.get();
            isArr = ev::toBool(ev::call(isArrFn, ev::undefined(), std::span<const Value>(&arg, 1)).value);
        }
        if (isArr) {
            int len = satCast<int>(ev::toDouble(ev::getProperty(obj.get(), "length")));
            if (len == 0 || len > 4) {
                err = "Failed to execute 'roundRect': 1 to 4 radii required";
                return false;
            }
            SkVector items[4];
            for (int i = 0; i < len; ++i) {
                Value itemVal = ev::getElement(obj.get(), static_cast<uint32_t>(i));
                if (!parseSingleRadius(itemVal, items[i], err)) return false;
            }
            if (len == 1) {
                radii[0] = radii[1] = radii[2] = radii[3] = items[0];
            } else if (len == 2) {
                radii[0] = items[0]; // top-left
                radii[1] = items[1]; // top-right
                radii[2] = items[0]; // bottom-right
                radii[3] = items[1]; // bottom-left
            } else if (len == 3) {
                radii[0] = items[0]; // top-left
                radii[1] = items[1]; // top-right
                radii[2] = items[2]; // bottom-right
                radii[3] = items[1]; // bottom-left
            } else if (len == 4) {
                radii[0] = items[0]; // top-left
                radii[1] = items[1]; // top-right
                radii[2] = items[2]; // bottom-right
                radii[3] = items[3]; // bottom-left
            }
            return true;
        } else {
            SkVector r;
            if (!parseSingleRadius(obj.get(), r, err)) return false;
            for (int i = 0; i < 4; ++i) radii[i] = r;
            return true;
        }
    }
    for (int i = 0; i < 4; ++i) radii[i].set(0.0f, 0.0f);
    return true;
}

void HostCanvas2DCell::beginPath() noexcept {
    if (auto* cs = scene()) cs->beginPath();
}

void HostCanvas2DCell::closePath() noexcept {
    if (auto* cs = scene()) cs->closePath();
}

void HostCanvas2DCell::reset() noexcept {
    if (auto* cs = scene()) cs->reset();
}

void HostCanvas2DCell::fillRect(double x, double y, double w, double h) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
    if (auto* cs = scene()) {
        cs->fillRect(static_cast<float>(x), static_cast<float>(y),
                     static_cast<float>(w), static_cast<float>(h));
    }
}

void HostCanvas2DCell::strokeRect(double x, double y, double w, double h) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
    if (auto* cs = scene()) {
        cs->strokeRect(static_cast<float>(x), static_cast<float>(y),
                       static_cast<float>(w), static_cast<float>(h));
    }
}

void HostCanvas2DCell::clearRect(double x, double y, double w, double h) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
    if (auto* cs = scene()) {
        cs->clearRect(static_cast<float>(x), static_cast<float>(y),
                      static_cast<float>(w), static_cast<float>(h));
    }
}

void HostCanvas2DCell::moveTo(double x, double y) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    if (auto* cs = scene()) cs->moveTo(static_cast<float>(x), static_cast<float>(y));
}

void HostCanvas2DCell::lineTo(double x, double y) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    if (auto* cs = scene()) cs->lineTo(static_cast<float>(x), static_cast<float>(y));
}

void HostCanvas2DCell::rect(double x, double y, double w, double h) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
    if (auto* cs = scene()) {
        cs->rect(static_cast<float>(x), static_cast<float>(y),
                 static_cast<float>(w), static_cast<float>(h));
    }
}

void HostCanvas2DCell::arcTo(double x1, double y1, double x2, double y2, double r) noexcept {
    if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) ||
        !std::isfinite(y2) || !std::isfinite(r)) return;
    if (auto* cs = scene()) {
        cs->arcTo(static_cast<float>(x1), static_cast<float>(y1),
                  static_cast<float>(x2), static_cast<float>(y2), static_cast<float>(r));
    }
}

void HostCanvas2DCell::bezierCurveTo(double cp1x, double cp1y, double cp2x, double cp2y,
                                     double x, double y) noexcept {
    if (!std::isfinite(cp1x) || !std::isfinite(cp1y) || !std::isfinite(cp2x) ||
        !std::isfinite(cp2y) || !std::isfinite(x) || !std::isfinite(y)) return;
    if (auto* cs = scene()) {
        cs->bezierCurveTo(static_cast<float>(cp1x), static_cast<float>(cp1y),
                          static_cast<float>(cp2x), static_cast<float>(cp2y),
                          static_cast<float>(x), static_cast<float>(y));
    }
}

void HostCanvas2DCell::quadraticCurveTo(double cpx, double cpy, double x, double y) noexcept {
    if (!std::isfinite(cpx) || !std::isfinite(cpy) || !std::isfinite(x) || !std::isfinite(y)) return;
    if (auto* cs = scene()) {
        cs->quadraticCurveTo(static_cast<float>(cpx), static_cast<float>(cpy),
                             static_cast<float>(x), static_cast<float>(y));
    }
}

void HostCanvas2DCell::arc(double cx, double cy, double r, double sa, double ea, bool acw) noexcept {
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(r) ||
        !std::isfinite(sa) || !std::isfinite(ea)) return;
    if (auto* cs = scene()) {
        cs->arc(static_cast<float>(cx), static_cast<float>(cy), static_cast<float>(r),
                static_cast<float>(sa), static_cast<float>(ea), acw);
    }
}

void HostCanvas2DCell::ellipse(double cx, double cy, double rx, double ry, double rot,
                               double sa, double ea, bool acw) noexcept {
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(rx) || !std::isfinite(ry) ||
        !std::isfinite(rot) || !std::isfinite(sa) || !std::isfinite(ea)) return;
    if (auto* cs = scene()) {
        cs->ellipse(static_cast<float>(cx), static_cast<float>(cy),
                    static_cast<float>(rx), static_cast<float>(ry), static_cast<float>(rot),
                    static_cast<float>(sa), static_cast<float>(ea), acw);
    }
}

void installCanvas2DPaths(ev::ClassBinding<HostCanvas2DCell>& cls) {
    cls.method<&HostCanvas2DCell::beginPath>("beginPath");
    cls.method<&HostCanvas2DCell::closePath>("closePath");

    cls.rawMethod("fill", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (auto* cs = cell->scene()) {
            HostCanvasPath2D* path = !a.empty() ? hostCanvasPath2DOf(a[0]) : nullptr;
            std::string fillRule = "nonzero";
            if (path) {
                if (a.size() > 1 && ev::isString(a[1])) fillRule = ev::toUtf8(a[1]);
                cs->fill(path->snapshot(), fillRule);
            } else {
                if (!a.empty() && ev::isString(a[0])) fillRule = ev::toUtf8(a[0]);
                cs->fill(fillRule);
            }
        }
        return ev::undefined();
    });

    cls.rawMethod("stroke", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (auto* cs = cell->scene()) {
            HostCanvasPath2D* path = !a.empty() ? hostCanvasPath2DOf(a[0]) : nullptr;
            if (path) {
                cs->stroke(path->snapshot());
            } else {
                cs->stroke();
            }
        }
        return ev::undefined();
    });

    cls.rawMethod("clip", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (auto* cs = cell->scene()) {
            HostCanvasPath2D* path = !a.empty() ? hostCanvasPath2DOf(a[0]) : nullptr;
            std::string fillRule = "nonzero";
            if (path) {
                if (a.size() > 1 && ev::isString(a[1])) fillRule = ev::toUtf8(a[1]);
                cs->clip(path->snapshot(), fillRule);
            } else {
                if (!a.empty() && ev::isString(a[0])) fillRule = ev::toUtf8(a[0]);
                cs->clip(fillRule);
            }
        }
        return ev::undefined();
    });

    cls.method<&HostCanvas2DCell::reset>("reset");
    cls.method<&HostCanvas2DCell::fillRect>("fillRect");
    cls.method<&HostCanvas2DCell::strokeRect>("strokeRect");
    cls.method<&HostCanvas2DCell::clearRect>("clearRect");
    cls.method<&HostCanvas2DCell::moveTo>("moveTo");
    cls.method<&HostCanvas2DCell::lineTo>("lineTo");
    cls.method<&HostCanvas2DCell::rect>("rect");

    cls.rawMethod("roundRect", 4, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* cs = cell->scene();
        if (!cs || a.size() < 4) return ev::undefined();
        float x = static_cast<float>(ev::toDouble(a[0]));
        float y = static_cast<float>(ev::toDouble(a[1]));
        float w = static_cast<float>(ev::toDouble(a[2]));
        float h = static_cast<float>(ev::toDouble(a[3]));
        SkVector radii[4];
        std::string err;
        Value rVal = a.size() > 4 ? a[4] : ev::undefined();
        if (!parseRoundRectRadii(rVal, radii, err)) {
            return ev::throwRangeError(err);
        }
        cs->roundRect(x, y, w, h, radii);
        return ev::undefined();
    });

    cls.method<&HostCanvas2DCell::arc>("arc");
    cls.method<&HostCanvas2DCell::arcTo>("arcTo");
    cls.method<&HostCanvas2DCell::bezierCurveTo>("bezierCurveTo");
    cls.method<&HostCanvas2DCell::quadraticCurveTo>("quadraticCurveTo");
    cls.method<&HostCanvas2DCell::ellipse>("ellipse");

    cls.rawMethod("polyline", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* cs = cell->scene();
        if (!cs || a.empty()) return ev::undefined();
        auto tinfo = ev::typedArrayInfo(a[0]);
        if (tinfo.data && tinfo.byteLength >= sizeof(float) * 2) {
            int numPoints = static_cast<int>(tinfo.byteLength / (sizeof(float) * 2));
            cs->polyline(reinterpret_cast<const float*>(tinfo.data), numPoints);
            return ev::undefined();
        }
        if (ev::isObject(a[0])) {
            uint32_t len = 0;
            if (lengthWithin(ev::toDouble(ev::getProperty(a[0], "length")), kMaxHostListLength, len) &&
                len >= 2) {
                std::vector<float> pts;
                pts.reserve(len);
                for (uint32_t i = 0; i < len; ++i) {
                    pts.push_back(static_cast<float>(ev::toDouble(ev::getElement(a[0], i))));
                }
                cs->polyline(pts.data(), static_cast<int>(pts.size() / 2));
            }
        }
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
