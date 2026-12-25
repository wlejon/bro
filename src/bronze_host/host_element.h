#pragma once

// Elements (host_element.cpp), and the parts of the element surface split out
// of it: style, dataset and classList, forms, validity, mutation, interaction
// and geometry (host_element_*.cpp).

#include "dom/pseudo_id.h"
#include "embed/embed.h"
#include "embed/embed_host_class.h"
#include "embed/embed_object_builder.h"

#include <span>
#include <string>
#include <vector>

namespace bro::dom {
class Document;
class Element;
struct AbsoluteRect;
}  // namespace bro::dom

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

using HostClass = bronze::embed::HostClass;
struct HostNodeState;
using ObjectBuilder = bronze::embed::ObjectBuilder;

// THE element wrapper for `el` — built on first ask, the same value every time
// after that, because identity is what a UI tests (`event.target === this.dom`).
// Answers null for nullptr, so it can be handed a parent/sibling lookup result
// directly.
Value hostElementValue(dom::Element* el);
// Event handler content attributes (`onclick="..."`) run through dom's
// attribute handler hook, compiled on first use (host_element.cpp).
void installAttributeHandlerHook();

// The dom::Element behind a wrapper, or nullptr for any other value. This is
// what makes `parent.appendChild(child)` possible: the wrapper is an embed
// handle whose data is its registry entry.
dom::Element* hostElementOf(Value v);

// getComputedStyle(el): the LIVE resolved-value declaration for an element
// wrapper — used widths off the layout box, lengths in px, colours as rgb() —
// resolved by layout::computedProperty, the same function bro's own JS
// bindings answer from. Anything that is not an element wrapper answers an
// object whose properties are all the empty string, which is what those
// bindings do too.
/// Scrolls whatever holds `el` as far as it takes to show it, and no further.
void hostRevealElement(dom::Element* el);
Value hostComputedStyleFor(Value elValue, Value pseudo = ev::undefined());

// Record a wrapper this file did not build — dom_globals.cpp's canvas, which
// is an element plus a drawing buffer — so it keeps its identity in the
// registry like any other.
void noteHostElementValue(dom::Element* el, Value v);

bool isCanvasTag(const std::string& tag);
bool isImgTag(const std::string& tag);

// The class every element is born on. Exposed so that a SUBCLASS — `Image`,
// today the only one — can chain its prototype onto it.
const HostClass& elementHostClass();

// A fresh object that is ALREADY an element handle — what every element
// wrapper in this layer must be built on, so hostElementOf() can recover the
// dom::Element* from a value the program hands back to appendChild.
Value makeElementHandleObject(dom::Element* el);

// The whole element surface — identity, style, classList, attributes, the
// tree, geometry, focus, and the event target — onto an object under
// construction. Shared, so a canvas is an element that also has a drawing
// buffer rather than a separate kind of thing that happens to look like one.
void installElementCore(ObjectBuilder& b, dom::Element* el);

// Installs Element/HTMLElement as a real class. Must run BEFORE any element
// value is built, or those elements are born on the bare handle shape and
// carry no members at all.
void installElementGlobals();

// An element and nothing more (host_element.cpp); a canvas (dom_globals.cpp).
Value makePlainElementValue(dom::Element* el);
Value makeCanvasElementValue(dom::Element* el);

// The host object this layer handed the program for `el` — the canvas value
// from document.createElement('canvas') — or undefined for an element it
// never wrapped. This is what makes `event.target === canvas` true inside a
// compiled listener, and it is identity, not a rebuild: the same Value the
// program already holds.
Value hostValueForElement(dom::Element* el);
Value describeTarget(dom::Element* el);

// ---------------------------------------------------------------------------
// Style & dataset decomposition (host_element_style.cpp / dataset.cpp / forms.cpp)
// ---------------------------------------------------------------------------
Value makeStyleObject(HostNodeState* st);
/// `transition`: that ::view-transition pseudo-element's instead.
Value makeComputedStyleObject(HostNodeState* st, const char* pseudo = nullptr,
                              dom::PseudoId transition = dom::PseudoId::None);
void decorateElementStyle(ObjectBuilder& b);

Value makeDatasetObject(HostNodeState* st);
// A DOMTokenList over the element's `attr` (classList: "class", relList: "rel").
Value makeTokenListObject(HostNodeState* st, const std::string& attr);
// The element's one DOMTokenList over `attr`, other than classList.
Value reflectedTokenList(HostNodeState* st, const char* attr);
void decorateElementDataset(ObjectBuilder& b);

void decorateElementForms(ObjectBuilder& b);
void decorateInputProto(ObjectBuilder& b);  // HTMLInputElement.prototype
void decorateTextareaProto(ObjectBuilder& b);  // HTMLTextAreaElement.prototype
void decorateInputNumbers(ObjectBuilder& b);  // valueAsNumber and its kin (host_input_numbers.cpp)
// host_form_controls.cpp: `labels` of the labelable elements; showPicker of an
// input and a select.
void decorateLabels(ObjectBuilder& b);
void decorateInputPickers(ObjectBuilder& b);
void decorateInputPicture(ObjectBuilder& b);  // an image button's width and height (host_element_image.cpp)
void decorateSelectProto(ObjectBuilder& b);
// host_table_elements.cpp: rows, cells, captions and their methods.
void decorateTableProto(ObjectBuilder& b);
void decorateTableSectionProto(ObjectBuilder& b);
void decorateTableRowProto(ObjectBuilder& b);
void decorateTableCellProto(ObjectBuilder& b);
void decorateCanvasProto(ObjectBuilder& b);  // HTMLCanvasElement.prototype (dom_canvas.cpp)
void decorateElementMutate(ObjectBuilder& b);
void decorateElementNamespacedAttributes(ObjectBuilder& b);  // host_element_attrs_ns.cpp
void decorateElementInteraction(ObjectBuilder& b);
void decorateElementGeometry(ObjectBuilder& b);
dom::AbsoluteRect borderBoxOf(dom::Element* el);
// How far client coordinates sit above `el`'s document coordinates: the app
// document's root scroller (viewport) offset, 0 in any other document (an
// iframe, a secondary window, a system panel). borderBoxOf / clientRectsOf
// are document coordinates; a CSSOM client rect subtracts this.
float viewportScrollOf(const dom::Element* el);
// The root scroller of the app document is the viewport, unless <html> is a
// scroll container of its own with somewhere to scroll (an app that sizes it
// to the window and lets it overflow). `el` is the element that plays that
// part when it is <html>; null means the viewport.
dom::Element* rootScrollerElement();
// window.scrollY: the root scroller's offset.
float rootScrollY();
// window.scrollTo(_, y): move the root scroller.
void scrollRootTo(float y, bool smooth = false);
// Whether a scroll of `el` (null: the viewport) takes time: what `options`
// says of `behavior`, else the scroller's CSS scroll-behavior. Never for a
// person who asked for reduced motion.
bool scrollIsSmooth(Value options, dom::Element* el);
// Scroll `el` to (left, top), at once or over the next frames.
void scrollElementTo(dom::Element* el, double left, double top, bool smooth);
// Element.getClientRects(): one border box per line fragment for an inline
// element, the border box otherwise, none for display:none/contents. Same
// coordinate space as borderBoxOf.
std::vector<dom::AbsoluteRect> clientRectsOf(dom::Element* el);
// What a ResizeObserver is told of: the content and border box in the
// element's own px, whatever it is transformed by, and the content box's
// place in the padding box. All 0 for what has no box or is an inline one.
struct ObservedBox {
    double contentW = 0, contentH = 0, borderW = 0, borderH = 0, padLeft = 0, padTop = 0;
};
ObservedBox observedBoxOf(dom::Element* el);

// Install the constraint-validation pattern tester (layout::form_validation)
// on top of this realm's RegExp. Called once, when the host globals go in.
void installHostPatternTester();
Value makeLiveHTMLCollection(dom::Element* root, dom::Document* fixed, std::string selector);
// getElementsByTagNameNS(namespace, localName) under `root`, or in the whole
// document without one.
Value makeLiveCollectionNS(dom::Element* root, dom::Document* fixed, std::span<const Value> args);

}  // namespace bro::bronze_host
