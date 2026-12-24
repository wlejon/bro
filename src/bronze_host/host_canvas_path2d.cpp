#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_canvas2d_paths.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "embed/embed_bind.h"
#include <utility>

namespace bro::bronze_host {

namespace {

HostClass g_path2DClass;

void path2dDtor(void* p) {
    delete static_cast<HostCanvasPath2D*>(p);
}

} // namespace

void HostCanvasPath2D::arc(float cx, float cy, float radius, float startAngle, float endAngle, bool acw) noexcept {
    canvas::addArc(path, cx, cy, radius, startAngle, endAngle, acw);
}

void HostCanvasPath2D::arcTo(float x1, float y1, float x2, float y2, float radius) noexcept {
    canvas::openedAt(path, x1, y1).arcTo({x1, y1}, {x2, y2}, radius);
}

void HostCanvasPath2D::ellipse(float cx, float cy, float rx, float ry, float rotation,
                              float startAngle, float endAngle, bool acw) noexcept {
    canvas::addEllipse(path, cx, cy, rx, ry, rotation, startAngle, endAngle, acw);
}

void HostCanvasPath2D::rect(float x, float y, float w, float h) noexcept {
    path.addRect(gfx::Rect::xywh(x, y, w, h));
}

void HostCanvasPath2D::roundRect(float x, float y, float w, float h, const gfx::Point (&radii)[4]) {
    path.addRRect(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h).sorted(), radii));
}

HostCanvasPath2D* hostCanvasPath2DOf(Value v) {
    return static_cast<HostCanvasPath2D*>(g_path2DClass.unwrap(v));
}

Value makePath2DValue() {
    auto* p = new HostCanvasPath2D();
    return g_path2DClass.make(p, path2dDtor);
}

Value makePath2DValue(gfx::Path path) {
    auto* p = new HostCanvasPath2D{std::move(path)};
    return g_path2DClass.make(p, path2dDtor);
}

void installPath2DClass() {
    if (!firstInRealm(&g_path2DClass)) return;

    ev::bindClass<HostCanvasPath2D, &g_path2DClass>(g_path2DClass, "Path2D")
        .rawCtor(0, [](Value, std::span<const Value> a) -> Value {
            auto* p = new HostCanvasPath2D();
            if (!a.empty()) {
                if (HostCanvasPath2D* other = hostCanvasPath2DOf(a[0])) {
                    p->path = other->path;
                } else if (ev::isString(a[0])) {
                    if (auto svg = gfx::parseSvgPath(ev::toUtf8(a[0]))) p->path = std::move(*svg);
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
                    gfx::Point radii[4];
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
                            gfx::Path src = other->path;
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
                                src = src.transformed({ma, mb, mc, md, me, mf});
                            }
                            p->path.addPath(src);
                        }
                    }
                }
                return ev::undefined();
            });
        })
        .install();
}

} // namespace bro::bronze_host
