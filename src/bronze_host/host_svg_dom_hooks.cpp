// `__bro_geometry.svgDom`: what the SVG DOM (js/svg_dom.js,
// js/svg_dom_elements.js) asks the engine for.
//
//   animated(el, name)        an attribute's animated text, or undefined
//   lengthPx(el, text, axis)  a length in user units; axis 0 is of the
//                             viewport's width, 1 its height, 2 its diagonal
//   textChars(el)             ten numbers for each character: start x y, end
//                             x y, rotation, its cell's x y width height, and
//                             its advance
//   elementsIn(svg, x, y, width, height, enclosed, within)    a NodeList
//   elementIn(svg, x, y, width, height, enclosed, el)
//                             the graphics elements a rectangle meets or, when
//                             enclosed, has all of in it
//   setPaused(el, paused), paused(el), setTime(el, s), time(el)
//                             the clock of the outermost <svg> around el
//   beginAt(anim, s), endAt(anim, s)
//   startTime(anim), simpleDuration(anim)     seconds, or NaN for none
//   targetOf(anim)            the element it animates, or null

#include "bronze_host/host_svg_dom_hooks.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/svg_animation.h"
#include "engine/engine.h"
#include "layout/svg_common.h"
#include "layout/svg_hit.h"
#include "layout/svg_text.h"

#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// The element an animation call is about, with its document's animations
// brought up to date with the tree; false when the document has none.
struct Timed {
    dom::Element* el = nullptr;
    dom::SvgAnimations* animations = nullptr;
    double now = 0;

    explicit Timed(std::span<const Value> a) : el(hostElementOf(argAt(a, 0))) {
        if (!el || !el->document()) return;
        if (engine::Engine* eng = hostEngine()) eng->flushLayoutForRead(el->document());
        animations = el->document()->svgAnimations();
        now = el->document()->animationTime();
    }
    explicit operator bool() const { return animations != nullptr; }
};

Value noTime() { return ev::fromDouble(std::numeric_limits<double>::quiet_NaN()); }

// x, y, width and height from argument `i` on.
gfx::Rect areaAt(std::span<const Value> a, size_t i) {
    return gfx::Rect::xywh(static_cast<float>(numAt(a, i)), static_cast<float>(numAt(a, i + 1)),
                           static_cast<float>(numAt(a, i + 2)), static_cast<float>(numAt(a, i + 3)));
}

}  // namespace

void installSvgDomHooks() {
    ObjectBuilder b;

    b.def("animated", 2, [](Value, std::span<const Value> a) {
        dom::Element* el = hostElementOf(argAt(a, 0));
        if (!el || !el->document() || !el->document()->svgAnimations()) return ev::undefined();
        const std::string name = hostDomString(argAt(a, 1));
        if (engine::Engine* eng = hostEngine()) eng->flushLayoutForRead(el->document());
        const std::string* text = el->document()->svgAnimations()->attribute(el, name);
        return text ? ev::fromUtf8(*text) : ev::undefined();
    });

    b.def("lengthPx", 3, [](Value, std::span<const Value> a) {
        dom::Element* el = hostElementOf(argAt(a, 0));
        const std::string text = hostDomString(argAt(a, 1));
        const int axis = static_cast<int>(numAt(a, 2));
        if (!el) return ev::fromDouble(0);
        if (engine::Engine* eng = hostEngine(); eng && el->document()) eng->flushLayoutForRead(el->document());
        float w = 0, h = 0;
        layout::svgcommon::viewportOf(el, w, h);
        const float of = axis == 0 ? w : axis == 1 ? h : std::sqrt((w * w + h * h) * 0.5f);
        if (!(of > 0) && text.find('%') != std::string::npos) return ev::fromDouble(0);
        return ev::fromDouble(layout::svgcommon::lengthOf(text, el, of));
    });

    b.def("textChars", 1, [](Value, std::span<const Value> a) {
        std::vector<double> out;
        dom::Element* el = hostElementOf(argAt(a, 0));
        engine::Engine* eng = hostEngine();
        if (el && eng && el->document() && eng->renderer()) {
            eng->flushLayoutForRead(el->document());
            layout::RendererTextMeasurer measurer(eng->renderer());
            for (const layout::SvgCharBox& c : layout::svgTextChars(el, measurer)) {
                for (const float v : {c.start.x, c.start.y, c.end.x, c.end.y, c.rotation, c.extent.left, c.extent.top,
                                      c.extent.width(), c.extent.height(), c.advance})
                    out.push_back(v);
            }
        }
        return hostArrayOf(out.size(), [&out](size_t i) { return ev::fromDouble(out[i]); });
    });

    b.def("elementsIn", 7, [](Value, std::span<const Value> a) {
        const dom::Element* svg = hostElementOf(argAt(a, 0));
        engine::Engine* eng = hostEngine();
        if (!svg || !eng || !svg->document()) return makeStaticNodeList({});
        eng->flushLayoutForRead(svg->document());
        return makeStaticNodeList(
            layout::svgElementsIn(svg, areaAt(a, 1), boolAt(a, 5), hostElementOf(argAt(a, 6)), eng->renderer()));
    });
    b.def("elementIn", 7, [](Value, std::span<const Value> a) {
        const dom::Element* svg = hostElementOf(argAt(a, 0));
        const dom::Element* el = hostElementOf(argAt(a, 6));
        engine::Engine* eng = hostEngine();
        if (!svg || !el || !eng || !svg->document()) return ev::fromBool(false);
        eng->flushLayoutForRead(svg->document());
        return ev::fromBool(layout::svgElementIn(svg, el, areaAt(a, 1), boolAt(a, 5), eng->renderer()));
    });

    b.def("setPaused", 2, [](Value, std::span<const Value> a) {
        const bool pause = boolAt(a, 1);
        if (const dom::Element* el = hostElementOf(argAt(a, 0)); el && el->document()) el->document()->ensureSvgAnimations();
        if (const Timed t(a); t) t.animations->setPaused(t.el, pause, t.now);
        return ev::undefined();
    });
    b.def("paused", 1, [](Value, std::span<const Value> a) {
        const Timed t(a);
        return ev::fromBool(t && t.animations->paused(t.el));
    });
    // What a moved clock or a begin gives is there to read at once, so these
    // sample now rather than at the next style resolve.
    b.def("setTime", 2, [](Value, std::span<const Value> a) {
        const double seconds = numAt(a, 1);
        if (const dom::Element* el = hostElementOf(argAt(a, 0)); el && el->document()) el->document()->ensureSvgAnimations();
        if (const Timed t(a); t) {
            t.animations->setCurrentTime(t.el, seconds, t.now);
            t.animations->sample(t.now);
        }
        return ev::undefined();
    });
    b.def("time", 1, [](Value, std::span<const Value> a) {
        const Timed t(a);
        return ev::fromDouble(t ? t.animations->currentTime(t.el, t.now) : 0.0);
    });
    b.def("beginAt", 2, [](Value, std::span<const Value> a) {
        const double seconds = numAt(a, 1);
        if (const Timed t(a); t) {
            t.animations->beginAt(t.el, seconds, t.now);
            t.animations->sample(t.now);
        }
        return ev::undefined();
    });
    b.def("endAt", 2, [](Value, std::span<const Value> a) {
        const double seconds = numAt(a, 1);
        if (const Timed t(a); t) {
            t.animations->endAt(t.el, seconds, t.now);
            t.animations->sample(t.now);
        }
        return ev::undefined();
    });
    b.def("startTime", 1, [](Value, std::span<const Value> a) {
        const Timed t(a);
        return t ? ev::fromDouble(t.animations->startTime(t.el)) : noTime();
    });
    b.def("simpleDuration", 1, [](Value, std::span<const Value> a) {
        const Timed t(a);
        return t ? ev::fromDouble(t.animations->simpleDuration(t.el)) : noTime();
    });
    b.def("targetOf", 1, [](Value, std::span<const Value> a) {
        const Timed t(a);
        dom::Element* target = t ? t.animations->targetOf(t.el) : nullptr;
        return target ? hostElementValue(target) : ev::null();
    });

    if (ev::GlobalValue geometry = ev::globalValue("__bro_geometry"); geometry.found && ev::isObject(geometry.value))
        ev::setProperty(geometry.value, "svgDom", b.get());
}

}  // namespace bro::bronze_host
