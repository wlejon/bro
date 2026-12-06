#include "bronze_host/host_canvas2d_matrix.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include <cmath>

namespace bro::bronze_host {

void Affine2D::reset() {
    a = 1.0; b = 0.0;
    c = 0.0; d = 1.0;
    e = 0.0; f = 0.0;
}

void Affine2D::translate(double tx, double ty) {
    e += a * tx + c * ty;
    f += b * tx + d * ty;
}

void Affine2D::scale(double sx, double sy) {
    a *= sx;
    b *= sx;
    c *= sy;
    d *= sy;
}

void Affine2D::rotate(double angleRad) {
    double cosA = std::cos(angleRad);
    double sinA = std::sin(angleRad);
    double na = a * cosA + c * sinA;
    double nb = b * cosA + d * sinA;
    double nc = -a * sinA + c * cosA;
    double nd = -b * sinA + d * cosA;
    a = na; b = nb;
    c = nc; d = nd;
}

void Affine2D::transform(double a2, double b2, double c2, double d2, double e2, double f2) {
    double na = a * a2 + c * b2;
    double nb = b * a2 + d * b2;
    double nc = a * c2 + c * d2;
    double nd = b * c2 + d * d2;
    double ne = a * e2 + c * f2 + e;
    double nf = b * e2 + d * f2 + f;
    a = na; b = nb;
    c = nc; d = nd;
    e = ne; f = nf;
}

void Affine2D::set(double na, double nb, double nc, double nd, double ne, double nf) {
    a = na; b = nb;
    c = nc; d = nd;
    e = ne; f = nf;
}

bool Affine2D::invert(double x, double y, double& outX, double& outY) const {
    double det = a * d - b * c;
    if (std::abs(det) < 1e-12) return false;
    double invDet = 1.0 / det;
    double dx = x - e;
    double dy = y - f;
    outX = (d * dx - c * dy) * invDet;
    outY = (-b * dx + a * dy) * invDet;
    return true;
}

Canvas2DTransformTracker::Canvas2DTransformTracker() {
    current_.reset();
}

void Canvas2DTransformTracker::save() {
    stack_.push_back(current_);
    for (auto& h : saveHooks_) h();
}

void Canvas2DTransformTracker::restore() {
    if (!stack_.empty()) {
        current_ = stack_.back();
        stack_.pop_back();
    }
    for (auto& h : restoreHooks_) h();
}

void Canvas2DTransformTracker::translate(double tx, double ty) {
    current_.translate(tx, ty);
}

void Canvas2DTransformTracker::scale(double sx, double sy) {
    current_.scale(sx, sy);
}

void Canvas2DTransformTracker::rotate(double angle) {
    current_.rotate(angle);
}

void Canvas2DTransformTracker::transform(double a, double b, double c, double d, double e, double f) {
    current_.transform(a, b, c, d, e, f);
}

void Canvas2DTransformTracker::setTransform(double a, double b, double c, double d, double e, double f) {
    current_.set(a, b, c, d, e, f);
}

void Canvas2DTransformTracker::resetTransform() {
    current_.reset();
}

void Canvas2DTransformTracker::reset() {
    current_.reset();
    stack_.clear();
}

Value Canvas2DTransformTracker::toDOMMatrixValue() const {
    return makeHostMatrix2DValue(current_.a, current_.b, current_.c, current_.d, current_.e, current_.f);
}

void HostCanvas2DCell::save() noexcept {
    if (tracker) tracker->save();
    if (auto* cs = scene()) cs->save();
}

void HostCanvas2DCell::restore() noexcept {
    if (tracker) tracker->restore();
    if (auto* cs = scene()) cs->restore();
}

void HostCanvas2DCell::translate(double tx, double ty) noexcept {
    if (!std::isfinite(tx) || !std::isfinite(ty)) return;
    if (tracker) tracker->translate(tx, ty);
    if (auto* cs = scene()) cs->translate(static_cast<float>(tx), static_cast<float>(ty));
}

void HostCanvas2DCell::scale(double sx, double sy) noexcept {
    if (!std::isfinite(sx) || !std::isfinite(sy)) return;
    if (tracker) tracker->scale(sx, sy);
    if (auto* cs = scene()) cs->scale(static_cast<float>(sx), static_cast<float>(sy));
}

void HostCanvas2DCell::rotate(double angle) noexcept {
    if (!std::isfinite(angle)) return;
    if (tracker) tracker->rotate(angle);
    if (auto* cs = scene()) cs->rotate(static_cast<float>(angle));
}

void HostCanvas2DCell::transform(double a, double b, double c, double d, double e, double f) noexcept {
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) ||
        !std::isfinite(d) || !std::isfinite(e) || !std::isfinite(f)) return;
    if (tracker) tracker->transform(a, b, c, d, e, f);
    if (auto* cs = scene()) {
        cs->transform(static_cast<float>(a), static_cast<float>(b),
                      static_cast<float>(c), static_cast<float>(d),
                      static_cast<float>(e), static_cast<float>(f));
    }
}

void HostCanvas2DCell::resetTransform() noexcept {
    if (tracker) tracker->resetTransform();
    if (auto* cs = scene()) cs->resetTransform();
}

void installCanvas2DTransformMethods(ev::ClassBinding<HostCanvas2DCell>& cls) {
    cls.rawMethod("isPointInPath", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* cs = cell->scene();
        if (!cs || a.empty()) return ev::fromBool(false);
        HostCanvasPath2D* path = hostCanvasPath2DOf(a[0]);
        size_t argIdx = path ? 1 : 0;
        if (a.size() < argIdx + 2) return ev::fromBool(false);
        double x = ev::toDouble(a[argIdx]);
        double y = ev::toDouble(a[argIdx + 1]);
        std::string fillRule = "nonzero";
        if (a.size() > argIdx + 2 && ev::isString(a[argIdx + 2])) {
            fillRule = ev::toUtf8(a[argIdx + 2]);
        }
        double localX = x, localY = y;
        if (cell->tracker && !cell->tracker->current().invert(x, y, localX, localY)) {
            return ev::fromBool(false);
        }
        bool in = false;
        if (path) {
            in = cs->isPointInPath(path->snapshot(), static_cast<float>(localX),
                                   static_cast<float>(localY), fillRule);
        } else {
            in = cs->isPointInPath(static_cast<float>(localX),
                                   static_cast<float>(localY), fillRule);
        }
        return ev::fromBool(in);
    });

    cls.method<&HostCanvas2DCell::save>("save");
    cls.method<&HostCanvas2DCell::restore>("restore");
    cls.method<&HostCanvas2DCell::translate>("translate");
    cls.method<&HostCanvas2DCell::scale>("scale");
    cls.method<&HostCanvas2DCell::rotate>("rotate");

    cls.rawMethod("setTransform", 6, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* tracker = cell->tracker.get();
        if (a.empty()) {
            if (tracker) tracker->resetTransform();
            if (auto* cs = cell->scene()) cs->resetTransform();
            return ev::undefined();
        }
        if (a.size() == 1 && ev::isObject(a[0])) {
            auto member = [&a](const char* key, bool& present) {
                Value v = ev::getProperty(a[0], key);
                present = ev::isNumber(v);
                return present ? ev::toDouble(v) : 0.0;
            };
            bool hasA = false, hasD = false, unused = false;
            const double ma = member("a", hasA);
            const double mb = member("b", unused);
            const double mc = member("c", unused);
            const double md = member("d", hasD);
            const double me = member("e", unused);
            const double mf = member("f", unused);
            if (hasA && hasD) {
                if (tracker) tracker->setTransform(ma, mb, mc, md, me, mf);
                if (auto* cs = cell->scene()) {
                    cs->setTransform(static_cast<float>(ma), static_cast<float>(mb),
                                     static_cast<float>(mc), static_cast<float>(md),
                                     static_cast<float>(me), static_cast<float>(mf));
                }
                return ev::undefined();
            }
        }
        if (a.size() >= 6) {
            double ma = ev::toDouble(a[0]);
            double mb = ev::toDouble(a[1]);
            double mc = ev::toDouble(a[2]);
            double md = ev::toDouble(a[3]);
            double me = ev::toDouble(a[4]);
            double mf = ev::toDouble(a[5]);
            if (tracker) tracker->setTransform(ma, mb, mc, md, me, mf);
            if (auto* cs = cell->scene()) {
                cs->setTransform(static_cast<float>(ma), static_cast<float>(mb),
                                 static_cast<float>(mc), static_cast<float>(md),
                                 static_cast<float>(me), static_cast<float>(mf));
            }
        } else {
            if (tracker) tracker->resetTransform();
            if (auto* cs = cell->scene()) cs->resetTransform();
        }
        return ev::undefined();
    });

    cls.method<&HostCanvas2DCell::resetTransform>("resetTransform");
    cls.method<&HostCanvas2DCell::transform>("transform");

    cls.rawMethod("getTransform", 0, [](Value self, std::span<const Value>) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        return cell->tracker ? cell->tracker->toDOMMatrixValue()
                             : makeHostMatrix2DValue(1, 0, 0, 1, 0, 0);
    });
}

}  // namespace bro::bronze_host
