#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "gfx/gpu.h"
#include "bronze_host/host_canvas2d_element.h"
#include "bronze_host/host_canvas2d_font.h"
#include "bronze_host/host_canvas2d_matrix.h"
#include "bronze_host/host_canvas2d_pixels.h"
#include "bronze_host/host_canvas_gradient.h"
#include "bronze_host/host_canvas_pattern.h"
#include "bronze_host/host_canvas_source.h"
#include "bronze_host/host_canvas_wide.h"
#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_canvas2d_paths.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_video_frame.h"
#include "bronze_host/webgpu_bindings.h"
#include "canvas/canvas2d.h"
#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "layout/computed_style.h"
#include "layout/el_video.h"
#include "layout/svg_paint.h"
#include "render/image_store.h"
#include "util/string_utils.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace bro::bronze_host {

HostClass g_canvas2DContextClass;

namespace {

void canvas2dCellDtor(void* p) {
    delete static_cast<HostCanvas2DCell*>(p);
}

std::string colorToRGBA(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return util::serializeCanvasColor(r, g, b, a);
}

canvas::FilterColor canvasCurrentColor(dom::Element* el) {
    canvas::FilterColor c;
    engine::Engine* eng = hostEngine();
    el = liveCanvasElementFor(el);
    if (!el || !eng) return c;
    eng->flushLayoutForRead(el->document());
    const std::string color = layout::computedProperty(el, "color", eng->textMetrics());
    uint8_t r, g, b, a;
    if (canvas::parseCSSColor(color, r, g, b, a)) c = {r, g, b, a};
    return c;
}

bool parseStyleColor(dom::Element* el, const std::string& str, uint8_t& r, uint8_t& g,
                     uint8_t& b, uint8_t& a) {
    if (util::toLower(util::trim(str)) == "currentcolor") {
        const canvas::FilterColor c = canvasCurrentColor(el);
        r = c.r; g = c.g; b = c.b; a = c.a;
        return true;
    }
    return canvas::parseCSSColor(str, r, g, b, a);
}

// A colour for a style of `cs`: rounded to bytes and brought into sRGB where
// that is what the canvas holds, else as it was written.
bool parseStyleColorFor(const canvas::CanvasScene& cs, dom::Element* el, const std::string& str, gfx::Color& c) {
    if (!cs.format().plain() && util::toLower(util::trim(str)) != "currentcolor")
        return canvas::parseCSSColorUnclipped(str, c);
    uint8_t r, g, b, a;
    if (!parseStyleColor(el, str, r, g, b, a)) return false;
    c = gfx::Color::rgba8(r, g, b, a);
    return true;
}

// A gradient made by a context of `cs`.
Value gradientFor(const canvas::CanvasScene* cs, Value gradient) {
    if (auto* g = hostCanvasGradientOf(gradient)) g->unclipped = cs && !cs->format().plain();
    return gradient;
}

canvas::FilterColor filterCurrentColor(dom::Element* el, const std::string& value) {
    if (util::toLower(value).find("drop-shadow") == std::string::npos) return {};
    return canvasCurrentColor(el);
}

canvas::FilterLengthContext filterLengthContext(dom::Element* el) {
    const CanvasLengths of = canvasLengthsOf(el);
    canvas::FilterLengthContext cx;
    cx.viewportW = of.viewportW;
    cx.viewportH = of.viewportH;
    cx.rootFontSize = of.rootFontSize;
    return cx;
}

// drawImage along one axis: the part [s, s + sn) of a picture `size` long, to
// go to [d, d + dn). A negative length names the same stretch from its other
// end, and what of the part is beyond the picture takes its share of the place
// with it. False when nothing is left to draw.
bool fitDrawnAxis(float& s, float& sn, float& d, float& dn, float size) {
    if (!std::isfinite(s) || !std::isfinite(sn) || !std::isfinite(d) || !std::isfinite(dn)) return false;
    if (sn < 0) { s += sn; sn = -sn; }
    if (dn < 0) { d += dn; dn = -dn; }
    if (sn == 0 || dn == 0) return false;
    const float scale = dn / sn;
    if (s < 0) {
        d -= s * scale;
        dn += s * scale;
        sn += s;
        s = 0;
    }
    if (const float beyond = s + sn - size; beyond > 0) {
        sn -= beyond;
        dn -= beyond * scale;
    }
    return sn > 0 && dn > 0;
}

// drawFocusIfNeeded: the ring in the colour of the outline a focused control
// has, whatever the context's own state is.
void drawFocusRing(canvas::CanvasScene& cs, const gfx::Path* path) {
    cs.save();
    cs.setGlobalAlpha(1.0f);
    cs.setGlobalCompositeOperation(0);
    cs.setShadowColor(0, 0, 0, 0);
    cs.setFilter("none");
    cs.setLineDash({});
    cs.setLineWidth(2.0f);
    cs.setStrokeColor(0x1a, 0x73, 0xe8, 0xff);
    if (path) cs.stroke(*path);
    else cs.stroke();
    cs.restore();
}

Value setCanvasStyle(HostCanvas2DCell* cell, bool fill, std::span<const Value> a) {
    auto* cs = cell->scene();
    if (!cs || a.empty() || !cell->styles) return ev::undefined();
    ev::Persistent& custom = fill ? cell->styles->fill : cell->styles->stroke;
    if (ev::isObject(a[0])) {
        if (auto* grad = hostCanvasGradientOf(a[0])) {
            const bool plain = cs->format().plain();
            if (fill) cs->setFillShader(grad->buildShader(plain));
            else cs->setStrokeShader(grad->buildShader(plain));
            custom.set(a[0]);
        } else if (auto* pat = hostCanvasPatternOf(a[0])) {
            if (fill) cs->setFillPattern(pat->data);
            else cs->setStrokePattern(pat->data);
            custom.set(a[0]);
        }
        return ev::undefined();
    }
    std::string str = ev::toUtf8(a[0]);
    if (gfx::Color c; parseStyleColorFor(*cs, cell->el, str, c)) {
        custom.set(ev::undefined());
        if (fill) cs->setFillColor(c);
        else cs->setStrokeColor(c);
    }
    return ev::undefined();
}

}  // namespace

canvas::CanvasScene* HostCanvas2DCell::scene() const noexcept {
    return own ? own.get() : liveCanvasSceneFor(el);
}

double HostCanvas2DCell::lineWidthGet() const noexcept {
    if (auto* cs = scene()) return cs->lineWidth();
    return 1.0;
}

void HostCanvas2DCell::lineWidthSet(double v) noexcept {
    if (auto* cs = scene()) cs->setLineWidth(static_cast<float>(v));
}

double HostCanvas2DCell::miterLimitGet() const noexcept {
    if (auto* cs = scene()) return cs->miterLimit();
    return 10.0;
}

void HostCanvas2DCell::miterLimitSet(double v) noexcept {
    if (auto* cs = scene()) cs->setMiterLimit(static_cast<float>(v));
}

double HostCanvas2DCell::globalAlphaGet() const noexcept {
    if (auto* cs = scene()) return cs->globalAlpha();
    return 1.0;
}

void HostCanvas2DCell::globalAlphaSet(double v) noexcept {
    if (auto* cs = scene()) cs->setGlobalAlpha(static_cast<float>(v));
}

double HostCanvas2DCell::shadowBlurGet() const noexcept {
    if (auto* cs = scene()) return cs->shadowBlur();
    return 0.0;
}

void HostCanvas2DCell::shadowBlurSet(double v) noexcept {
    if (auto* cs = scene()) cs->setShadowBlur(static_cast<float>(v));
}

double HostCanvas2DCell::shadowOffsetXGet() const noexcept {
    if (auto* cs = scene()) return cs->shadowOffsetX();
    return 0.0;
}

void HostCanvas2DCell::shadowOffsetXSet(double v) noexcept {
    if (auto* cs = scene()) cs->setShadowOffsetX(static_cast<float>(v));
}

double HostCanvas2DCell::shadowOffsetYGet() const noexcept {
    if (auto* cs = scene()) return cs->shadowOffsetY();
    return 0.0;
}

void HostCanvas2DCell::shadowOffsetYSet(double v) noexcept {
    if (auto* cs = scene()) cs->setShadowOffsetY(static_cast<float>(v));
}

double HostCanvas2DCell::lineDashOffsetGet() const noexcept {
    if (auto* cs = scene()) return cs->lineDashOffset();
    return 0.0;
}

void HostCanvas2DCell::lineDashOffsetSet(double v) noexcept {
    if (auto* cs = scene()) cs->setLineDashOffset(static_cast<float>(v));
}

bool HostCanvas2DCell::imageSmoothingEnabledGet() const noexcept {
    if (auto* cs = scene()) return cs->imageSmoothingEnabled();
    return true;
}

void HostCanvas2DCell::imageSmoothingEnabledSet(bool v) noexcept {
    if (auto* cs = scene()) cs->setImageSmoothingEnabled(v);
}

double HostCanvas2DCell::canvasWidthGet() const noexcept {
    if (auto* cs = scene()) return cs->width();
    return 0.0;
}

double HostCanvas2DCell::canvasHeightGet() const noexcept {
    if (auto* cs = scene()) return cs->height();
    return 0.0;
}

// A property the scene keeps as the text it was given.
template <auto Get, auto Set>
static void textProp(auto& cls, const char* name, const char* initial) {
    static const char* const fallback = initial;
    cls.rawProp(name,
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) return ev::fromUtf8((cs->*Get)());
            return ev::fromUtf8(fallback);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) (cs->*Set)(ev::toUtf8(a[0]));
            return ev::undefined();
        });
}

void installCanvas2DContextClass() {
    if (!firstInRealm(&g_canvas2DContextClass)) return;

    auto cls = ev::bindClass<HostCanvas2DCell>(true);
    cls.rawCtor(0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError("Illegal constructor");
    });

    cls.rawProp("fillStyle",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (cell->styles && !cell->styles->fill.get().isUndefined()) {
                return cell->styles->fill.get();
            }
            if (auto* cs = cell->scene()) {
                uint8_t r, g, b, a;
                cs->getFillColor(r, g, b, a);
                return ev::fromUtf8(colorToRGBA(r, g, b, a));
            }
            return ev::fromUtf8("#000000");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            return setCanvasStyle(cell, true, a);
        });

    cls.rawProp("strokeStyle",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (cell->styles && !cell->styles->stroke.get().isUndefined()) {
                return cell->styles->stroke.get();
            }
            if (auto* cs = cell->scene()) {
                uint8_t r, g, b, a;
                cs->getStrokeColor(r, g, b, a);
                return ev::fromUtf8(colorToRGBA(r, g, b, a));
            }
            return ev::fromUtf8("#000000");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            return setCanvasStyle(cell, false, a);
        });

    cls.prop<&HostCanvas2DCell::lineWidthGet, &HostCanvas2DCell::lineWidthSet>("lineWidth");

    cls.rawProp("lineCap",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                int v = cs->lineCap();
                return ev::fromUtf8(v == 1 ? "round" : (v == 2 ? "square" : "butt"));
            }
            return ev::fromUtf8("butt");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (s == "butt") cs->setLineCap(0);
                else if (s == "round") cs->setLineCap(1);
                else if (s == "square") cs->setLineCap(2);
            }
            return ev::undefined();
        });

    cls.rawProp("lineJoin",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                int v = cs->lineJoin();
                return ev::fromUtf8(v == 1 ? "round" : (v == 2 ? "bevel" : "miter"));
            }
            return ev::fromUtf8("miter");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (s == "miter") cs->setLineJoin(0);
                else if (s == "round") cs->setLineJoin(1);
                else if (s == "bevel") cs->setLineJoin(2);
            }
            return ev::undefined();
        });

    cls.prop<&HostCanvas2DCell::miterLimitGet, &HostCanvas2DCell::miterLimitSet>("miterLimit");
    cls.prop<&HostCanvas2DCell::globalAlphaGet, &HostCanvas2DCell::globalAlphaSet>("globalAlpha");

    cls.rawProp("globalCompositeOperation",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                static const char* names[] = {
                    "source-over", "source-in", "source-out", "source-atop",
                    "destination-over", "destination-in", "destination-out", "destination-atop",
                    "lighten", "darken", "xor", "lighter",
                    "multiply", "screen", "overlay",
                    "color-dodge", "color-burn", "hard-light", "soft-light",
                    "difference", "exclusion",
                    "copy", "hue", "saturation", "color", "luminosity"
                };
                int v = cs->globalCompositeOperation();
                return ev::fromUtf8((v >= 0 && v < 26) ? names[v] : "source-over");
            }
            return ev::fromUtf8("source-over");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                static const char* names[] = {
                    "source-over", "source-in", "source-out", "source-atop",
                    "destination-over", "destination-in", "destination-out", "destination-atop",
                    "lighten", "darken", "xor", "lighter",
                    "multiply", "screen", "overlay",
                    "color-dodge", "color-burn", "hard-light", "soft-light",
                    "difference", "exclusion",
                    "copy", "hue", "saturation", "color", "luminosity"
                };
                for (int i = 0; i < 26; ++i) {
                    if (s == names[i]) {
                        cs->setGlobalCompositeOperation(i);
                        break;
                    }
                }
            }
            return ev::undefined();
        });

    cls.rawProp("textAlign",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                static const char* names[] = {"start", "center", "right", "end", "left"};
                int v = cs->textAlign();
                return ev::fromUtf8((v >= 0 && v <= 4) ? names[v] : "start");
            }
            return ev::fromUtf8("start");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (s == "start") cs->setTextAlign(0);
                else if (s == "center") cs->setTextAlign(1);
                else if (s == "right") cs->setTextAlign(2);
                else if (s == "end") cs->setTextAlign(3);
                else if (s == "left") cs->setTextAlign(4);
            }
            return ev::undefined();
        });

    cls.rawProp("textBaseline",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                static const char* names[] = {"alphabetic", "top", "middle", "bottom", "hanging", "ideographic"};
                int v = cs->textBaseline();
                return ev::fromUtf8((v >= 0 && v <= 5) ? names[v] : "alphabetic");
            }
            return ev::fromUtf8("alphabetic");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (s == "alphabetic") cs->setTextBaseline(0);
                else if (s == "top") cs->setTextBaseline(1);
                else if (s == "middle") cs->setTextBaseline(2);
                else if (s == "bottom") cs->setTextBaseline(3);
                else if (s == "hanging") cs->setTextBaseline(4);
                else if (s == "ideographic") cs->setTextBaseline(5);
            }
            return ev::undefined();
        });

    cls.rawProp("direction",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                int v = cs->direction();
                return ev::fromUtf8(v == 1 ? "rtl" : (v == 2 ? "inherit" : "ltr"));
            }
            return ev::fromUtf8("ltr");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (s == "ltr") cs->setDirection(0);
                else if (s == "rtl") cs->setDirection(1);
                else if (s == "inherit") cs->setDirection(2);
            }
            return ev::undefined();
        });

    textProp<&canvas::CanvasScene::letterSpacing, &canvas::CanvasScene::setLetterSpacing>(cls, "letterSpacing", "0px");
    textProp<&canvas::CanvasScene::wordSpacing, &canvas::CanvasScene::setWordSpacing>(cls, "wordSpacing", "0px");
    textProp<&canvas::CanvasScene::fontKerning, &canvas::CanvasScene::setFontKerning>(cls, "fontKerning", "auto");
    textProp<&canvas::CanvasScene::textRendering, &canvas::CanvasScene::setTextRendering>(cls, "textRendering", "auto");

    cls.rawProp("font",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) return ev::fromUtf8(cs->fontString());
            return ev::fromUtf8("10px sans-serif");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                cs->setFont(canvasFontInPx(ev::toUtf8(a[0]), cell->el));
            }
            return ev::undefined();
        });

    cls.prop<&HostCanvas2DCell::shadowBlurGet, &HostCanvas2DCell::shadowBlurSet>("shadowBlur");
    cls.prop<&HostCanvas2DCell::shadowOffsetXGet, &HostCanvas2DCell::shadowOffsetXSet>("shadowOffsetX");
    cls.prop<&HostCanvas2DCell::shadowOffsetYGet, &HostCanvas2DCell::shadowOffsetYSet>("shadowOffsetY");

    cls.rawProp("shadowColor",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) {
                uint8_t r, g, b, a;
                cs->getShadowColor(r, g, b, a);
                return ev::fromUtf8(colorToRGBA(r, g, b, a));
            }
            return ev::fromUtf8("rgba(0, 0, 0, 0)");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (gfx::Color c; parseStyleColorFor(*cs, cell->el, s, c)) cs->setShadowColor(c);
            }
            return ev::undefined();
        });

    cls.prop<&HostCanvas2DCell::imageSmoothingEnabledGet,
             &HostCanvas2DCell::imageSmoothingEnabledSet>("imageSmoothingEnabled");

    cls.rawProp("imageSmoothingQuality",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            static const char* names[] = {"low", "medium", "high"};
            int q = 0;
            if (auto* cs = cell->scene()) q = cs->imageSmoothingQuality();
            return ev::fromUtf8(names[(q >= 0 && q <= 2) ? q : 0]);
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                std::string s = ev::toUtf8(a[0]);
                if (s == "low") cs->setImageSmoothingQuality(0);
                else if (s == "medium") cs->setImageSmoothingQuality(1);
                else if (s == "high") cs->setImageSmoothingQuality(2);
            }
            return ev::undefined();
        });

    cls.rawProp("filter",
        [](Value self, std::span<const Value>) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene()) return ev::fromUtf8(cs->filterString());
            return ev::fromUtf8("none");
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* cell = unwrapCanvas2D(self);
            if (!cell) return ev::throwTypeError("Illegal invocation");
            if (auto* cs = cell->scene(); cs && !a.empty()) {
                const std::string value = ev::toUtf8(a[0]);
                const canvas::FilterColor color = filterCurrentColor(cell->el, value);
                cs->setFilter(value, color, filterLengthContext(cell->el),
                              [&](const std::string& id, gfx::FilterRef source) -> gfx::FilterRef {
                                  dom::Element* el = liveCanvasElementFor(cell->el);
                                  engine::Engine* eng = hostEngine();
                                  if (!el || !eng) return source;
                                  eng->flushLayoutForRead(el->document());   // its colours are styles
                                  return layout::svgFilterById(el, id, float(cs->width()), float(cs->height()),
                                                               std::move(source));
                              });
            }
            return ev::undefined();
        });

    cls.prop<&HostCanvas2DCell::lineDashOffsetGet, &HostCanvas2DCell::lineDashOffsetSet>("lineDashOffset");
    cls.prop<&HostCanvas2DCell::canvasWidthGet>("canvasWidth");
    cls.prop<&HostCanvas2DCell::canvasHeightGet>("canvasHeight");

    installCanvas2DPaths(cls);

    cls.rawMethod("fillText", 4, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (auto* cs = cell->scene(); cs && a.size() >= 3) {
            float maxWidth = -1.0f;
            if (a.size() >= 4 && !ev::isUndefined(a[3]) && !ev::isNull(a[3])) {
                maxWidth = static_cast<float>(ev::toDouble(a[3]));
            }
            cs->fillText(ev::toUtf8(a[0]), static_cast<float>(ev::toDouble(a[1])),
                         static_cast<float>(ev::toDouble(a[2])), maxWidth);
        }
        return ev::undefined();
    });

    cls.rawMethod("strokeText", 4, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (auto* cs = cell->scene(); cs && a.size() >= 3) {
            float maxWidth = -1.0f;
            if (a.size() >= 4 && !ev::isUndefined(a[3]) && !ev::isNull(a[3])) {
                maxWidth = static_cast<float>(ev::toDouble(a[3]));
            }
            cs->strokeText(ev::toUtf8(a[0]), static_cast<float>(ev::toDouble(a[1])),
                           static_cast<float>(ev::toDouble(a[2])), maxWidth);
        }
        return ev::undefined();
    });

    cls.rawMethod("measureText", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        std::string s = a.empty() ? "" : ev::toUtf8(a[0]);
        canvas::CanvasTextMetrics m;
        if (auto* cs = cell->scene()) m = cs->measureText(s);
        ObjectBuilder obj;
        obj.set("width", ev::fromDouble(m.width));
        obj.set("actualBoundingBoxLeft", ev::fromDouble(m.actualLeft));
        obj.set("actualBoundingBoxRight", ev::fromDouble(m.actualRight));
        obj.set("actualBoundingBoxAscent", ev::fromDouble(m.actualAscent));
        obj.set("actualBoundingBoxDescent", ev::fromDouble(m.actualDescent));
        obj.set("fontBoundingBoxAscent", ev::fromDouble(m.fontAscent));
        obj.set("fontBoundingBoxDescent", ev::fromDouble(m.fontDescent));
        obj.set("emHeightAscent", ev::fromDouble(m.emAscent));
        obj.set("emHeightDescent", ev::fromDouble(m.emDescent));
        obj.set("hangingBaseline", ev::fromDouble(m.hangingBaseline));
        obj.set("alphabeticBaseline", ev::fromDouble(m.alphabeticBaseline));
        obj.set("ideographicBaseline", ev::fromDouble(m.ideographicBaseline));
        return obj.get();
    });

    cls.rawMethod("setLineDash", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* cs = cell->scene();
        if (!cs || a.empty()) return ev::undefined();
        std::vector<float> segs;
        if (auto ta = ev::typedArrayInfo(a[0]); ta.data && ta.elementKind == ev::elements::Float32) {
            if (ta.elementCount > kMaxHostListLength) {
                return ev::throwRangeError("setLineDash: the segment list's length is not a valid list length");
            }
            const auto* p = reinterpret_cast<const float*>(ta.data);
            segs.assign(p, p + ta.elementCount);
        } else if (ev::isObject(a[0])) {
            ev::Persistent segObj(a[0]);
            uint32_t len = 0;
            if (!lengthWithin(ev::toDouble(ev::getProperty(segObj.get(), "length")), kMaxHostListLength, len)) {
                return ev::throwRangeError("setLineDash: the segment list's length is not a valid list length");
            }
            segs.reserve(len);
            for (uint32_t i = 0; i < len; ++i) {
                segs.push_back(static_cast<float>(ev::toDouble(ev::getElement(segObj.get(), i))));
            }
        }
        cs->setLineDash(segs);
        return ev::undefined();
    });

    cls.rawMethod("getLineDash", 0, [](Value self, std::span<const Value>) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* cs = cell->scene();
        if (!cs) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        const auto& d = cs->lineDash();
        return hostArrayOf(d.size(), [&d](size_t i) { return ev::fromDouble(d[i]); });
    });

    installCanvas2DTransformMethods(cls);

    cls.rawMethod("createLinearGradient", 4, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (a.size() < 4) return ev::undefined();
        float x0 = static_cast<float>(ev::toDouble(a[0]));
        float y0 = static_cast<float>(ev::toDouble(a[1]));
        float x1 = static_cast<float>(ev::toDouble(a[2]));
        float y1 = static_cast<float>(ev::toDouble(a[3]));
        return gradientFor(cell->scene(), makeLinearGradientValue(x0, y0, x1, y1));
    });

    cls.rawMethod("createRadialGradient", 6, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (a.size() < 6) return ev::undefined();
        float x0 = static_cast<float>(ev::toDouble(a[0]));
        float y0 = static_cast<float>(ev::toDouble(a[1]));
        float r0 = static_cast<float>(ev::toDouble(a[2]));
        float x1 = static_cast<float>(ev::toDouble(a[3]));
        float y1 = static_cast<float>(ev::toDouble(a[4]));
        float r1 = static_cast<float>(ev::toDouble(a[5]));
        return gradientFor(cell->scene(), makeRadialGradientValue(x0, y0, r0, x1, y1, r1));
    });

    cls.rawMethod("createConicGradient", 3, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        if (a.size() < 3) return ev::throwTypeError("createConicGradient: 3 arguments required");
        const double angle = ev::toDouble(a[0]), x = ev::toDouble(a[1]), y = ev::toDouble(a[2]);
        if (!std::isfinite(angle) || !std::isfinite(x) || !std::isfinite(y))
            return ev::throwTypeError("createConicGradient: the arguments must be finite");
        // (Whole turns come off while there is still a double's precision.)
        return gradientFor(cell->scene(), makeConicGradientValue(static_cast<float>(std::remainder(angle, 6.283185307179586)),
                                                                 static_cast<float>(x), static_cast<float>(y)));
    });

    cls.rawMethod("createPattern", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        const auto* cs = cell->scene();
        return createCanvasPatternValue(a, cs && !cs->format().plain());
    });

    cls.rawMethod("drawImage", 9, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        auto* cs = cell->scene();
        if (!cs || a.empty()) return ev::undefined();
        const Rooted src(a[0]);

        gfx::ImageRef img;
        gfx::PreloadRef upload;
        const bool deep = !cs->format().plain();
        int turned = 0;  // clockwise, for a video to be seen upright
        int shownW = 0, shownH = 0;   // the size a VideoFrame says it has, else 0: its picture's
        if (auto* bmp = hostImageBitmapOfMut(src)) {
            if (bmp->closed)
                return ev::throwValue(hostMakeDomError("InvalidStateError", "drawImage: the ImageBitmap is closed or transferred"));
            img = bmp->image(deep);
            if (!deep) upload = bmp->upload;
        } else if (const HostVideoFrame* frame = hostVideoFrameOf(src)) {
            if (!frame->picture) return ev::throwValue(hostMakeDomError("InvalidStateError", "drawImage: the VideoFrame is closed"));
            img = frame->image();
            shownW = frame->displayWidth;
            shownH = frame->displayHeight;
        } else if (const HostImage* el = hostImageOf(src)) {
            if (el->ok && (img = el->picture(deep)) && !deep && int64_t(img->width()) * img->height() >= gfx::kWorthPreloading) {
                upload = gfx::Gpu::preload(img);
            }
        } else if (canvas::CanvasScene* off = offscreenSceneOf(src)) {
            img = off->snapshotImage();
        } else if (dom::Element* srcEl = hostElementOf(src)) {
            if (isGpuCanvas(srcEl)) {
                img = gpuCanvasPicture(srcEl);
            } else if (auto* srcCs = static_cast<canvas::CanvasScene*>(srcEl->canvasScene())) {
                img = srcCs->snapshotImage();
            } else if (auto* vc = srcEl->videoControl()) {
                img = vc->picture();
                turned = vc->videoRotation();
            } else if (const auto& req = srcEl->imageRequest(); req && srcEl->tagName() == "image") {   // SVG's
                if (req->ready()) img = deep ? render::deepPictureOf(req->image()) : render::pictureOf(req->image());
            }
        }
        if (!img) return ev::undefined();
        const bool quarter = turned == 90 || turned == 270;
        const int imgW = shownW ? shownW : quarter ? img->height() : img->width();
        const int imgH = shownH ? shownH : quarter ? img->width() : img->height();

        float sx = 0, sy = 0, sw = static_cast<float>(imgW), sh = static_cast<float>(imgH);
        float dx = 0, dy = 0, dw = static_cast<float>(imgW), dh = static_cast<float>(imgH);

        if (a.size() >= 9) {
            sx = static_cast<float>(ev::toDouble(a[1]));
            sy = static_cast<float>(ev::toDouble(a[2]));
            sw = static_cast<float>(ev::toDouble(a[3]));
            sh = static_cast<float>(ev::toDouble(a[4]));
            dx = static_cast<float>(ev::toDouble(a[5]));
            dy = static_cast<float>(ev::toDouble(a[6]));
            dw = static_cast<float>(ev::toDouble(a[7]));
            dh = static_cast<float>(ev::toDouble(a[8]));
        } else if (a.size() >= 5) {
            dx = static_cast<float>(ev::toDouble(a[1]));
            dy = static_cast<float>(ev::toDouble(a[2]));
            dw = static_cast<float>(ev::toDouble(a[3]));
            dh = static_cast<float>(ev::toDouble(a[4]));
        } else if (a.size() >= 3) {
            dx = static_cast<float>(ev::toDouble(a[1]));
            dy = static_cast<float>(ev::toDouble(a[2]));
        }
        if (!fitDrawnAxis(sx, sw, dx, dw, static_cast<float>(imgW)) ||
            !fitDrawnAxis(sy, sh, dy, dh, static_cast<float>(imgH)))
            return ev::undefined();

        if (turned) {
            // The part asked for, found in the picture as it lies, and drawn
            // about its own middle, turned.
            const float w = static_cast<float>(img->width()), h = static_cast<float>(img->height());
            gfx::Rect from = gfx::Rect::xywh(w - sx - sw, h - sy - sh, sw, sh);
            if (turned == 90) from = gfx::Rect::xywh(sy, h - sx - sw, sh, sw);
            if (turned == 270) from = gfx::Rect::xywh(w - sy - sh, sx, sh, sw);
            if (quarter) std::swap(dw, dh);
            const float cx = dx + (quarter ? dh : dw) / 2, cy = dy + (quarter ? dw : dh) / 2;
            cs->save();
            cs->translate(cx, cy);
            cs->rotate(static_cast<float>(turned * 3.14159265358979323846 / 180.0));
            cs->drawImage(std::move(img), from.left, from.top, from.width(), from.height(), -dw / 2, -dh / 2, dw, dh);
            cs->restore();
            return ev::undefined();
        }
        if (shownW && shownH && (shownW != img->width() || shownH != img->height())) {
            const float kx = static_cast<float>(img->width()) / shownW, ky = static_cast<float>(img->height()) / shownH;
            sx *= kx, sw *= kx;
            sy *= ky, sh *= ky;
        }
        cs->drawImage(std::move(img), sx, sy, sw, sh, dx, dy, dw, dh, std::move(upload));
        return ev::undefined();
    });

    installCanvas2DPixels(cls);
    installCanvas2DElement(cls);

    // (element), or (path, element).
    cls.rawMethod("drawFocusIfNeeded", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        const HostCanvasPath2D* path = a.empty() ? nullptr : hostCanvasPath2DOf(a[0]);
        dom::Element* target = a.size() > (path ? 1u : 0u) ? hostElementOf(a[path ? 1 : 0]) : nullptr;
        if (!target) return ev::throwTypeError("drawFocusIfNeeded: an element is needed");
        auto* cs = cell->scene();
        const dom::Element* canvas = liveCanvasElementFor(cell->el);
        if (!cs || !canvas || !target->document() || target->document()->activeElement() != target) return ev::undefined();
        for (const dom::Element* p = target->parentElement(); p; p = p->parentElement()) {
            if (p != canvas) continue;
            drawFocusRing(*cs, path ? &path->path : nullptr);
            break;
        }
        return ev::undefined();
    });

    cls.install();
    g_canvas2DContextClass.alias("OffscreenCanvasRenderingContext2D");
}

Value makeCanvas2DContextValue(Value canvasVal, dom::Element* el, std::shared_ptr<canvas::CanvasScene> own,
                               const Canvas2DSettings& settings) {
    ev::Persistent canvasRoot(canvasVal);
    installCanvas2DContextClass();

    auto tracker = std::make_shared<Canvas2DTransformTracker>();
    auto styles = std::make_shared<Canvas2DCustomStyles>();
    tracker->addSaveHook([styles]() {
        styles->fillStack.emplace_back(styles->fill.get());
        styles->strokeStack.emplace_back(styles->stroke.get());
    });
    tracker->addRestoreHook([styles]() {
        if (!styles->fillStack.empty()) {
            styles->fill.set(styles->fillStack.back().get());
            styles->fillStack.pop_back();
        }
        if (!styles->strokeStack.empty()) {
            styles->stroke.set(styles->strokeStack.back().get());
            styles->strokeStack.pop_back();
        }
    });
    if (auto* cs = own ? own.get() : liveCanvasSceneFor(el)) {
        std::weak_ptr<Canvas2DTransformTracker> weakTracker = tracker;
        std::weak_ptr<Canvas2DCustomStyles> weakStyles = styles;
        cs->setResetHook([weakTracker, weakStyles]() {
            if (auto t = weakTracker.lock()) t->reset();
            if (auto s = weakStyles.lock()) s->reset();
        });
    }

    auto* cell = new HostCanvas2DCell;
    cell->el = el;
    cell->own = std::move(own);
    cell->tracker = std::move(tracker);
    cell->styles = std::move(styles);
    cell->settings = settings;
    if (auto* cs = cell->scene()) {
        cs->setFormat(formatOf(settings), settings.extendedRange);
        if (!settings.alpha) cs->setOpaque();
    }

    ObjectBuilder b(g_canvas2DContextClass.make(cell, canvas2dCellDtor, ev::Finalize::Deferred));
    b.set("canvas", canvasRoot.get());
    return b.get();
}

}  // namespace bro::bronze_host
