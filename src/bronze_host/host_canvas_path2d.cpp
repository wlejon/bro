// MSVC's <cmath> only defines M_PI under _USE_MATH_DEFINES, and it has to be
// set before the first include that pulls <math.h> in.
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_canvas2d_paths.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "embed/embed_bind.h"
#include <include/core/SkMatrix.h>
#include <include/core/SkRect.h>
#include <include/utils/SkParsePath.h>
#include <cmath>

namespace bro::bronze_host {

namespace {

HostClass g_path2DClass;

void path2dDtor(void* p) {
    delete static_cast<HostCanvasPath2D*>(p);
}

} // namespace

void HostCanvasPath2D::arc(float cx, float cy, float radius, float startAngle, float endAngle, bool acw) noexcept {
    float startDeg = startAngle * 180.0f / static_cast<float>(M_PI);
    float endDeg = endAngle * 180.0f / static_cast<float>(M_PI);

    float sweep = endDeg - startDeg;
    if (acw && sweep > 0) sweep -= 360.0f;
    else if (!acw && sweep < 0) sweep += 360.0f;

    SkRect oval = SkRect::MakeXYWH(cx - radius, cy - radius, radius * 2, radius * 2);

    float sx = cx + radius * std::cos(startAngle);
    float sy = cy + radius * std::sin(startAngle);

    canvas::openedAt(builder, sx, sy).lineTo(sx, sy);

    if (std::abs(sweep) >= 360.0f) {
        builder.addOval(oval, acw ? SkPathDirection::kCCW : SkPathDirection::kCW);
    } else {
        builder.arcTo(oval, startDeg, sweep, false);
    }
}

void HostCanvasPath2D::arcTo(float x1, float y1, float x2, float y2, float radius) noexcept {
    canvas::openedAt(builder, x1, y1).arcTo(SkPoint::Make(x1, y1), SkPoint::Make(x2, y2), radius);
}

void HostCanvasPath2D::ellipse(float cx, float cy, float rx, float ry, float rotation,
                              float startAngle, float endAngle, bool acw) noexcept {
    float startDeg = startAngle * 180.0f / static_cast<float>(M_PI);
    float endDeg = endAngle * 180.0f / static_cast<float>(M_PI);
    float sweep = endDeg - startDeg;
    if (acw && sweep > 0) sweep -= 360.0f;
    else if (!acw && sweep < 0) sweep += 360.0f;

    SkPathBuilder tmp;
    SkRect oval = SkRect::MakeXYWH(-rx, -ry, rx * 2, ry * 2);
    float sx = rx * std::cos(startAngle);
    float sy = ry * std::sin(startAngle);
    tmp.moveTo(sx, sy);
    if (std::abs(sweep) >= 360.0f) {
        tmp.addOval(oval, acw ? SkPathDirection::kCCW : SkPathDirection::kCW);
    } else {
        tmp.arcTo(oval, startDeg, sweep, false);
    }

    SkPath tmpPath = tmp.detach();
    SkMatrix mat;
    mat.setRotate(rotation * 180.0f / static_cast<float>(M_PI));
    mat.postTranslate(cx, cy);
    tmpPath = tmpPath.makeTransform(mat);

    builder.addPath(tmpPath);
}

void HostCanvasPath2D::rect(float x, float y, float w, float h) noexcept {
    builder.addRect(SkRect::MakeXYWH(x, y, w, h));
}

void HostCanvasPath2D::roundRect(float x, float y, float w, float h, const SkVector radii[4]) {
    SkRRect rrect;
    SkRect r = SkRect::MakeXYWH(x, y, w, h).makeSorted();
    rrect.setRectRadii(r, radii);
    builder.addRRect(rrect);
}

void HostCanvasPath2D::addPath(const SkPath& p) {
    builder.addPath(p);
}

HostCanvasPath2D* hostCanvasPath2DOf(Value v) {
    return static_cast<HostCanvasPath2D*>(g_path2DClass.unwrap(v));
}

Value makePath2DValue() {
    auto* p = new HostCanvasPath2D();
    return g_path2DClass.make(p, path2dDtor);
}

Value makePath2DValue(const SkPath& path) {
    auto* p = new HostCanvasPath2D();
    p->builder.addPath(path);
    return g_path2DClass.make(p, path2dDtor);
}

void installPath2DClass() {
    if (!firstInRealm(&g_path2DClass)) return;

    ev::bindClass<HostCanvasPath2D, &g_path2DClass>(g_path2DClass, "Path2D")
        .rawCtor(0, [](Value, std::span<const Value> a) -> Value {
            auto* p = new HostCanvasPath2D();
            if (!a.empty()) {
                if (HostCanvasPath2D* other = hostCanvasPath2DOf(a[0])) {
                    p->builder.addPath(other->snapshot());
                } else if (ev::isString(a[0])) {
                    std::string d = ev::toUtf8(a[0]);
                    SkPath svgPath;
                    if (SkParsePath::FromSVGString(d.c_str(), &svgPath)) {
                        p->builder.addPath(svgPath);
                    }
                }
            }
            return g_path2DClass.make(p, path2dDtor);
        })
        .method<&HostCanvasPath2D::closePath>("closePath", 0)
        .method<&HostCanvasPath2D::jsMoveTo>("moveTo", 2)
        .method<&HostCanvasPath2D::jsLineTo>("lineTo", 2)
        .method<&HostCanvasPath2D::jsQuadraticCurveTo>("quadraticCurveTo", 4)
        .method<&HostCanvasPath2D::jsBezierCurveTo>("bezierCurveTo", 6)
        .method<&HostCanvasPath2D::jsArc>("arc", 5)
        .method<&HostCanvasPath2D::jsArcTo>("arcTo", 5)
        .method<&HostCanvasPath2D::jsEllipse>("ellipse", 7)
        .method<&HostCanvasPath2D::jsRect>("rect", 4)
        .decorate([](ObjectBuilder& proto) {
            proto.def("roundRect", 4, [](Value self, std::span<const Value> a) -> Value {
                if (auto* p = hostCanvasPath2DOf(self)) {
                    if (a.size() < 4) return ev::undefined();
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
                    p->roundRect(x, y, w, h, radii);
                }
                return ev::undefined();
            });

            proto.def("addPath", 1, [](Value self, std::span<const Value> a) -> Value {
                if (auto* p = hostCanvasPath2DOf(self)) {
                    if (!a.empty()) {
                        if (auto* other = hostCanvasPath2DOf(a[0])) {
                            SkPath src = other->snapshot();
                            if (a.size() > 1 && ev::isObject(a[1])) {
                                const Value& m = a[1];  // the rooted slot, current across the reads
                                // A DOMMatrix2DInit: a..f, or m11.. when a member is absent.
                                auto member = [&m](const char* shortName, const char* longName, double dflt) {
                                    Value v = ev::getProperty(m, shortName);
                                    if (ev::isUndefined(v)) v = ev::getProperty(m, longName);
                                    return static_cast<float>(ev::isUndefined(v) ? dflt : ev::toDouble(v));
                                };
                                float ma = member("a", "m11", 1);
                                float mb = member("b", "m12", 0);
                                float mc = member("c", "m21", 0);
                                float md = member("d", "m22", 1);
                                float me = member("e", "m41", 0);
                                float mf = member("f", "m42", 0);
                                SkMatrix skMat;
                                skMat.setAll(ma, mc, me, mb, md, mf, 0, 0, 1);
                                src = src.makeTransform(skMat);
                            }
                            p->addPath(src);
                        }
                    }
                }
                return ev::undefined();
            });
        })
        .install();
}

} // namespace bro::bronze_host
