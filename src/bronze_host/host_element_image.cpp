// `Image` — which on the web is `HTMLImageElement`, one constructor under two
// names — as an ELEMENT class rather than a decoder that resembles one.
//
// three.js's ImageLoader builds its image with
// `document.createElementNS('http://www.w3.org/1999/xhtml', 'img')`, assigns
// `crossOrigin` and `src`, and waits for a `load` event; WebGLTextures then
// reads `image.width`/`image.height` and hands the element straight to
// texImage2D. Nothing on that path ever appends the image, which is why it
// could be served by a bare host handle with no node behind it — and why
// serving it that way looked right until a page appended one. The three.js
// editor appends several, and `appendChild` on something that is not a
// dom::Node is a TypeError with nowhere to go from there.
//
// So there is ONE img here and it is an element: `new Image()` creates a
// detached `<img>` and hands back its ordinary element wrapper, and
// `document.createElement('img')` hands back the wrapper for the element the
// document made. Both are born on this class's prototype, which chains to
// `Element.prototype` — so an img is `instanceof Image`, `instanceof Element`
// and a node, all three, and the two spellings produce the same shape rather
// than two shapes a library must not tell apart.
//
// The decoded pixels live in the node's registry entry (HostNodeState), which
// is what lets `hostImageOf` answer for an img element and lets
// webgl_textures.cpp keep asking one question.

#include "bronze_host/host_reflect.h"
#include "bronze_host/host_url_reflect.h"
#include "bronze_host/host_builder.h"  // ObjectBuilder, argAt
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node_sweep.h"

#include "bronze_host/host_values.h"

#include "css/zoom.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "layout/image_loading.h"

#include <cmath>
#include <memory>
#include <string>

namespace bro::bronze_host {

namespace {

HostClass g_imageClass;

// Whether a srcset or a <picture> may have a say in what `el` shows.
bool hasSourceSet(const dom::Element* el) {
    if (el->hasAttribute("srcset")) return true;
    const dom::Element* parent = el->parentElement();
    return parent && (parent->tagName() == "PICTURE" || parent->tagName() == "picture");
}

Value imageSrcGetter(Value self, std::span<const Value>) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return ev::fromUtf8(st && st->el ? reflectedUrl(st->el, "src") : std::string());
}

Value imageSrcSetter(Value self, std::span<const Value> a) {
    // Re-root before anything allocates: `self` is a plain copy, current only
    // at entry (embed.h's NativeFn contract).
    ev::Persistent receiver(self);
    const std::string src = hostDomString(argAt(a, 0));  // may run a toString()

    // Host pointers, read from the receiver's CURRENT address.
    HostNodeState* st = hostNodeStateOfValue(receiver.get());
    if (!st || !st->el) return ev::throwTypeError("img.src: the receiver is not an img");

    // The attribute, then the load: a stat and a header read here, the
    // decode on the store's threads (layout/image_loading.h). An image with
    // other sources to choose from waits for the checkpoint, when they are
    // all there.
    writeReflected(st->el, "src", src);
    st = hostNodeStateOfValue(receiver.get());
    if (st && st->el && !hasSourceSet(st->el)) layout::updateImageElement(st->el);
    return ev::undefined();
}

// The size it is drawn at, in CSS px, of an image that is rendered; else what
// the attribute says, or its natural size.
Value imageDimension(Value self, const char* attr, bool width) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st || !st->el) return ev::fromDouble(0);
    dom::Element* el = st->el;
    if (dom::isConnected(el)) {
        if (engine::Engine* eng = hostEngine()) eng->flushLayoutForRead(el->document());
        if (layout::isRenderedImage(el)) {
            const auto& box = el->layoutBox().contentRect;
            const double zoom = htmlayout::css::totalZoom(&el->computedStyle());
            return ev::fromDouble(std::round((width ? box.width : box.height) / (zoom > 0 ? zoom : 1.0)));
        }
    }
    double v = 0;
    // (-0.5 is the integer 0, not a negative one; + 0.0 makes -0 of it 0.)
    if (attributeNumber(el, attr, v) && v > -1) return ev::fromDouble(std::trunc(v) + 0.0);
    return ev::fromDouble(width ? el->imageNaturalWidth() : el->imageNaturalHeight());
}

void writeDimension(dom::Element* el, const char* attr, double v) {
    const uint32_t n = jsToUint32(v);
    writeReflected(el, attr, std::to_string(n > 2147483647u ? 0u : n));
}

Value setImageDimension(Value self, const char* attr, Value v) {
    const ev::Persistent receiver(self);
    const double n = hostNumber(v);
    HostNodeState* st = hostNodeStateOfValue(receiver.get());
    if (st && st->el) writeDimension(st->el, attr, n);
    return ev::undefined();
}

Value naturalDimension(Value self, bool width) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st || !st->el) return ev::fromDouble(0);
    return ev::fromDouble(width ? st->el->imageNaturalWidth() : st->el->imageNaturalHeight());
}

Value imageComplete(Value self, std::span<const Value>) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st || !st->el) return ev::fromBool(false);
    const dom::Element* el = st->el;
    if (!el->hasAttribute("srcset") && el->getAttribute("src").empty()) return ev::fromBool(true);
    return ev::fromBool(!el->imageChoice().due && el->imageComplete());
}

// The source it shows, as a URL.
Value imageCurrentSrc(Value self, std::span<const Value>) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st || !st->el) return ev::fromUtf8("");
    return ev::fromUtf8(resolvedUrl(st->el, st->el->imageProbedSrc()));
}

Value inputDimension(Value self, const char* attr, bool width) {
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st || !st->el || !dom::isImageButton(st->el)) return ev::fromDouble(0);
    return imageDimension(self, attr, width);
}

// The {x, y} an image button submits, which brokit's FormData asks for by
// Symbol.for('brokit.clickPoint'): where its picture was clicked last.
Value clickPoint(Value self, std::span<const Value>) {
    HostNodeState* st = hostNodeStateOfValue(self);
    const dom::ControlState* state = st && st->el ? st->el->controlState() : nullptr;
    const int x = state ? state->clickX : 0, y = state ? state->clickY : 0;
    ObjectBuilder point;
    point.set("x", static_cast<int32_t>(x));
    point.set("y", static_cast<int32_t>(y));
    return point.get();
}

// (A property keyed by a symbol is Object.defineProperty's to make.)
void defineClickPoint(Value proto) {
    const ev::Persistent target(proto);
    const ev::Persistent symbols(ev::globalValue("Symbol").value), objects(ev::globalValue("Object").value);
    const Value name = ev::fromUtf8("brokit.clickPoint");
    const ev::CallResult key =
        ev::call(ev::getProperty(symbols.get(), "for"), symbols.get(), std::span<const Value>(&name, 1));
    if (key.thrown) return;
    const ev::Persistent keyP(key.value);
    ObjectBuilder descriptor;
    descriptor.set("value", ev::makeFunction(clickPoint, 0, "clickPoint"));
    descriptor.set("writable", true);
    descriptor.set("configurable", true);
    const Value args[3] = {target.get(), keyP.get(), descriptor.get()};
    ev::call(ev::getProperty(objects.get(), "defineProperty"), objects.get(), std::span<const Value>(args, 3));
}

}  // namespace

void decorateInputPicture(ObjectBuilder& b) {
    defineClickPoint(b.get());
    b.accessor(
        "width", [](Value self, std::span<const Value>) { return inputDimension(self, "width", true); },
        [](Value self, std::span<const Value> a) { return setImageDimension(self, "width", argAt(a, 0)); });
    b.accessor(
        "height", [](Value self, std::span<const Value>) { return inputDimension(self, "height", false); },
        [](Value self, std::span<const Value> a) { return setImageDimension(self, "height", argAt(a, 0)); });
}

void decorateImageProto(ObjectBuilder& b) {
    b.accessor("src", imageSrcGetter, imageSrcSetter);

    b.accessor(
        "width", [](Value self, std::span<const Value>) { return imageDimension(self, "width", true); },
        [](Value self, std::span<const Value> a) { return setImageDimension(self, "width", argAt(a, 0)); });
    b.accessor(
        "height", [](Value self, std::span<const Value>) { return imageDimension(self, "height", false); },
        [](Value self, std::span<const Value> a) { return setImageDimension(self, "height", argAt(a, 0)); });
    b.accessor(
        "naturalWidth", [](Value self, std::span<const Value>) { return naturalDimension(self, true); }, nullptr);
    b.accessor(
        "naturalHeight", [](Value self, std::span<const Value>) { return naturalDimension(self, false); }, nullptr);
    b.accessor("complete", imageComplete, nullptr);
    b.accessor("currentSrc", imageCurrentSrc, nullptr);

    // decode(): the promise a loader awaits before it uses the pixels —
    // resolved when the decode off the page thread has landed (now, when it
    // already has), rejected with an EncodingError for a broken image or one
    // whose src changed before it landed.
    b.def("decode", 0, [](Value self, std::span<const Value>) {
        ev::Persistent p{ev::createPromise()};
        HostNodeState* st = hostNodeStateOfValue(self);
        auto settle = [p](bool ok) {
            if (ok) {
                ev::resolvePromise(p.get(), ev::undefined());
                return;
            }
            const ev::Persistent reason(hostMakeDomError("EncodingError", "the image could not be decoded"));
            ev::rejectPromise(p.get(), reason.get());
        };
        if (!st || !st->el) {
            settle(false);
            return p.get();
        }
        // The settle runs from the frame pump (or now), on the main thread.
        layout::whenImageSettled(st->el, settle);
        return p.get();
    });
}

namespace {

// `new Image(width, height)`: a detached <img>, with those attributes when
// they are given.
Value imageConstructor(Value self, std::span<const Value> a) {
    if (!ev::isObject(self)) return ev::throwTypeError("Image is a constructor: call it with new");
    if (constructsCustomizedBuiltin(self)) return constructCustomizedBuiltin(self);
    const bool sized[2] = {!argAt(a, 0).isUndefined(), !argAt(a, 1).isUndefined()};
    const ev::Persistent second(argAt(a, 1));
    const double w = sized[0] ? hostNumber(argAt(a, 0)) : 0;
    const double h = sized[1] ? hostNumber(second.get()) : 0;
    dom::Document* doc = currentHostDocument();  // the caller's own
    if (!doc) return ev::throwError("new Image(): the engine has no document");
    dom::Element* el = doc->createElement("img");
    if (!el) return ev::throwError("new Image(): the document refused an <img>");
    HostNodeState* st = hostNodeStateFor(el);
    if (st) st->fromImageConstructor = true;
    if (sized[0]) writeDimension(el, "width", w);
    if (sized[1]) writeDimension(el, "height", h);
    return hostElementValue(el);
}

}  // namespace

const HostClass& htmlImageElementClass() {
    return g_imageClass;
}

void installImageGlobal() {
    g_imageClass.install("HTMLImageElement", 0, imageConstructor, decorateImageProto);
    g_imageClass.alias("Image");
    g_imageClass.inherit(htmlElementHostClass());
    installReflection("HTMLImageElement", g_imageClass.prototype());
}

Value makeImageElementHandle(dom::Element* el) {
    HostNodeState* st = hostNodeStateFor(el);
    return g_imageClass.make(st, stateHandleDtor(st));
}

void primeImageFromMarkup(dom::Element* el) {
    // An <img> parsed from the page's own markup already carries its src, and
    // nothing will assign it again. Starting its load here, once, is what
    // makes the size true before the program's first read (from the header)
    // and the decode under way — the same answer the markup path gives on the
    // web. The layout walk sees the src already loaded and leaves it.
    if (!el->hasAttribute("src") && !hasSourceSet(el)) return;
    layout::updateImageElement(el);
}

}  // namespace bro::bronze_host
