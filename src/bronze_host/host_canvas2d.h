#pragma once

#include "bronze_host/host_canvas2d_settings.h"
#include "bronze_host/host_class.h"
#include "embed/embed_bind.h"

#include <memory>
#include <vector>

namespace bro::canvas { class CanvasScene; }
namespace bro::dom { class Element; }

namespace bro::bronze_host {

class Canvas2DTransformTracker;

// A gradient or pattern assigned to fillStyle/strokeStyle is answered back as
// the very object, so it is kept here (and saved/restored alongside the
// scene's state); a color is answered from the scene. Undefined in `fill` /
// `stroke` means the style is a color.
struct Canvas2DCustomStyles {
    bronze::embed::Persistent fill;
    bronze::embed::Persistent stroke;
    std::vector<bronze::embed::Persistent> fillStack;
    std::vector<bronze::embed::Persistent> strokeStack;

    void reset() {
        fill.set(bronze::embed::undefined());
        stroke.set(bronze::embed::undefined());
        fillStack.clear();
        strokeStack.clear();
    }
};

struct HostCanvas2DCell {
    dom::Element* el = nullptr;
    std::shared_ptr<canvas::CanvasScene> own;   // an OffscreenCanvas's; else el's
    std::shared_ptr<Canvas2DTransformTracker> tracker;
    std::shared_ptr<Canvas2DCustomStyles> styles;
    Canvas2DSettings settings;

    canvas::CanvasScene* scene() const noexcept;

    // Fast scalar properties (noexcept leaf C-ABI fast calls).
    double lineWidthGet() const noexcept;
    void lineWidthSet(double v) noexcept;
    double miterLimitGet() const noexcept;
    void miterLimitSet(double v) noexcept;
    double globalAlphaGet() const noexcept;
    void globalAlphaSet(double v) noexcept;
    double shadowBlurGet() const noexcept;
    void shadowBlurSet(double v) noexcept;
    double shadowOffsetXGet() const noexcept;
    void shadowOffsetXSet(double v) noexcept;
    double shadowOffsetYGet() const noexcept;
    void shadowOffsetYSet(double v) noexcept;
    double lineDashOffsetGet() const noexcept;
    void lineDashOffsetSet(double v) noexcept;
    bool imageSmoothingEnabledGet() const noexcept;
    void imageSmoothingEnabledSet(bool v) noexcept;
    double canvasWidthGet() const noexcept;
    double canvasHeightGet() const noexcept;

    // Fast path & rect methods (defined in host_canvas2d_paths.cpp).
    void beginPath() noexcept;
    void closePath() noexcept;
    void reset() noexcept;
    void fillRect(double x, double y, double w, double h) noexcept;
    void strokeRect(double x, double y, double w, double h) noexcept;
    void clearRect(double x, double y, double w, double h) noexcept;
    void moveTo(double x, double y) noexcept;
    void lineTo(double x, double y) noexcept;
    void rect(double x, double y, double w, double h) noexcept;
    void arcTo(double x1, double y1, double x2, double y2, double r) noexcept;
    void bezierCurveTo(double cp1x, double cp1y, double cp2x, double cp2y, double x, double y) noexcept;
    void quadraticCurveTo(double cpx, double cpy, double x, double y) noexcept;
    void arc(double cx, double cy, double r, double sa, double ea, bool acw) noexcept;
    void ellipse(double cx, double cy, double rx, double ry, double rot, double sa, double ea, bool acw) noexcept;

    // Fast state & transform methods (defined in host_canvas2d_matrix.cpp).
    void save() noexcept;
    void restore() noexcept;
    void translate(double tx, double ty) noexcept;
    void scale(double sx, double sy) noexcept;
    void rotate(double angle) noexcept;
    void transform(double a, double b, double c, double d, double e, double f) noexcept;
    void resetTransform() noexcept;
    void polyline(bronze::embed::Float32List pts) noexcept;
};

extern HostClass g_canvas2DContextClass;

inline HostCanvas2DCell* unwrapCanvas2D(bronze::embed::Value v) noexcept {
    return static_cast<HostCanvas2DCell*>(g_canvas2DContextClass.unwrap(v));
}

void installCanvas2DContextClass();
bronze::embed::Value makeCanvas2DContextValue(bronze::embed::Value canvasVal, dom::Element* el = nullptr,
                                              std::shared_ptr<canvas::CanvasScene> own = nullptr,
                                              const Canvas2DSettings& settings = {});
canvas::CanvasScene* liveCanvasSceneFor(dom::Element* el);
dom::Element* liveCanvasElementFor(dom::Element* el);

}  // namespace bro::bronze_host

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostCanvas2DCell,
                            bro::bronze_host::g_canvas2DContextClass,
                            "CanvasRenderingContext2D");
