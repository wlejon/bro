#pragma once

#include "bronze_host/host_class.h"
#include "canvas/canvas_path.h"
#include "embed/embed_bind.h"
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPath.h>
#include <include/core/SkRRect.h>

namespace bro::bronze_host {

struct HostCanvasPath2D {
    SkPathBuilder builder;

    SkPath snapshot() const {
        return builder.snapshot();
    }

    void closePath() noexcept { builder.close(); }
    void moveTo(float x, float y) noexcept { builder.moveTo(x, y); }
    void lineTo(float x, float y) noexcept { canvas::openedAt(builder, x, y).lineTo(x, y); }
    void quadraticCurveTo(float cpx, float cpy, float x, float y) noexcept {
        canvas::openedAt(builder, cpx, cpy).quadTo(cpx, cpy, x, y);
    }
    void bezierCurveTo(float cp1x, float cp1y, float cp2x, float cp2y, float x, float y) noexcept {
        canvas::openedAt(builder, cp1x, cp1y).cubicTo(cp1x, cp1y, cp2x, cp2y, x, y);
    }
    void arc(float cx, float cy, float radius, float startAngle, float endAngle, bool acw) noexcept;
    void arcTo(float x1, float y1, float x2, float y2, float radius) noexcept;
    void ellipse(float cx, float cy, float rx, float ry, float rotation,
                 float startAngle, float endAngle, bool acw) noexcept;
    void rect(float x, float y, float w, float h) noexcept;
    void roundRect(float x, float y, float w, float h, const SkVector radii[4]);
    void addPath(const SkPath& p);

    // JS HostFast wrappers with default-0 optional arguments.
    void jsMoveTo(std::optional<double> x, std::optional<double> y) noexcept {
        moveTo(static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)));
    }
    void jsLineTo(std::optional<double> x, std::optional<double> y) noexcept {
        lineTo(static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)));
    }
    void jsQuadraticCurveTo(std::optional<double> cpx, std::optional<double> cpy,
                            std::optional<double> x, std::optional<double> y) noexcept {
        quadraticCurveTo(static_cast<float>(cpx.value_or(0.0)), static_cast<float>(cpy.value_or(0.0)),
                         static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)));
    }
    void jsBezierCurveTo(std::optional<double> cp1x, std::optional<double> cp1y,
                         std::optional<double> cp2x, std::optional<double> cp2y,
                         std::optional<double> x, std::optional<double> y) noexcept {
        bezierCurveTo(static_cast<float>(cp1x.value_or(0.0)), static_cast<float>(cp1y.value_or(0.0)),
                      static_cast<float>(cp2x.value_or(0.0)), static_cast<float>(cp2y.value_or(0.0)),
                      static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)));
    }
    void jsArc(std::optional<double> x, std::optional<double> y, std::optional<double> radius,
               std::optional<double> startA, std::optional<double> endA, std::optional<bool> acw) noexcept {
        arc(static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)),
            static_cast<float>(radius.value_or(0.0)), static_cast<float>(startA.value_or(0.0)),
            static_cast<float>(endA.value_or(0.0)), acw.value_or(false));
    }
    void jsArcTo(std::optional<double> x1, std::optional<double> y1,
                 std::optional<double> x2, std::optional<double> y2,
                 std::optional<double> radius) noexcept {
        arcTo(static_cast<float>(x1.value_or(0.0)), static_cast<float>(y1.value_or(0.0)),
              static_cast<float>(x2.value_or(0.0)), static_cast<float>(y2.value_or(0.0)),
              static_cast<float>(radius.value_or(0.0)));
    }
    void jsEllipse(std::optional<double> x, std::optional<double> y,
                   std::optional<double> rx, std::optional<double> ry,
                   std::optional<double> rot, std::optional<double> startA,
                   std::optional<double> endA, std::optional<bool> acw) noexcept {
        ellipse(static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)),
                static_cast<float>(rx.value_or(0.0)), static_cast<float>(ry.value_or(0.0)),
                static_cast<float>(rot.value_or(0.0)), static_cast<float>(startA.value_or(0.0)),
                static_cast<float>(endA.value_or(0.0)), acw.value_or(false));
    }
    void jsRect(std::optional<double> x, std::optional<double> y,
                std::optional<double> w, std::optional<double> h) noexcept {
        rect(static_cast<float>(x.value_or(0.0)), static_cast<float>(y.value_or(0.0)),
             static_cast<float>(w.value_or(0.0)), static_cast<float>(h.value_or(0.0)));
    }
};

HostCanvasPath2D* hostCanvasPath2DOf(Value v);
Value makePath2DValue();
Value makePath2DValue(const SkPath& path);
void installPath2DClass();

} // namespace bro::bronze_host
