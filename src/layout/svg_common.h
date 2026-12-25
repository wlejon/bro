#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "gfx/geometry.h"
#include "gfx/path.h"

#include <bromath/color.h>

namespace bro::dom { class Element; }
namespace bro::render { class Renderer; }

// Shared SVG parsing helpers used by both the geometry path
// (svg_geometry.cpp, getBoundingClientRect) and the native paint traversal
// (svg_paint.cpp). All operate on the live DOM subtree of an <svg> element.
namespace bro::layout::svgcommon {

// Lowercase a string (ASCII).
std::string lower(std::string_view s);

// Attribute lookup: try the exact spelling first (JS setAttribute stores the
// name verbatim), then the lowercased one (set that way on an HTML-parsed element).
const std::string& attrOf(const dom::Element* el, const char* name);

// A length in px, its em, ex, mm and so on resolved, `%` against `refSize`
// (as its bare number when that is 0).
float lengthOf(const std::string& value, const dom::Element* el, float refSize, float fallback = 0.0f);

// An attribute as a number or length, `fallback` when absent or unparsable. A
// geometry property (x, width, cx, r, ...) a sheet sets on the shape comes
// before its attribute.
float attrFloat(const dom::Element* el, const char* name, float fallback = 0.0f);
float attrLength(const dom::Element* el, const char* name, float refSize, float fallback = 0.0f);

// Whitespace/comma separated float list (viewBox, polygon points).
std::vector<float> parseNumberList(const std::string& s);

// Elements that never render (defs/gradients/clip/mask/marker/pattern/filter
// primitives/metadata/…). `tag` must be lowercased.
bool isNonRendered(const std::string& tag);
// Whether an SVG element is not drawn where it stands: it or what it is in is
// one of those, or has display: none. Its styles are to be up to date.
bool notRendered(const dom::Element* el);

// SVG `transform` attribute list → matrix (operations compose left-to-right).
gfx::Matrix parseTransformList(const std::string& s);

// viewBox + preserveAspectRatio → viewport transform (user units → CSS px
// within the viewport). Identity when there is no usable viewBox.
gfx::Matrix viewportMatrix(float vpW, float vpH,
                        const std::string& viewBox, const std::string& par);

// The element's own transform contribution when mapping its geometry into the
// parent's user space: its <animateMotion>, the CSS transform properties
// (transform-origin and transform-box with them) or the `transform` attribute,
// plus x/y translation and the nested viewport transform for inner <svg>
// elements. `tag` must be lowercased. (svg_transform.cpp)
gfx::Matrix ownTransform(const dom::Element* el, const std::string& tag);
// The part of it a nested <svg>'s x, y, width, height and viewBox make.
gfx::Matrix innerViewport(const dom::Element* svg, float& width, float& height);

// The size percentages of `el` are of: its nearest <svg>'s viewBox, or box.
void viewportOf(const dom::Element* el, float& width, float& height);

// The box an SVG element's transform-origin and percentages are of, as its
// transform-box says: x, y, width, height.
void transformBox(const dom::Element* el, float (&out)[4]);

// What a walk of `root` (an outermost <svg>) knows that the tree does not: the
// box it is drawn into, and what measures its text. Per thread; nests.
class SvgPassScope {
public:
    SvgPassScope(const dom::Element* root, float width, float height, render::Renderer* renderer);
    ~SvgPassScope();
    SvgPassScope(const SvgPassScope&) = delete;
    SvgPassScope& operator=(const SvgPassScope&) = delete;
};

// The element an id names: under `root` (an <svg>), else anywhere in its
// document, as a page keeps its icons as symbols in an <svg> of their own.
const dom::Element* findById(const dom::Element* root, const std::string& id);
// Whether findById looked past an <svg> since this was last asked: what it drew
// then depends on more than the <svg> itself.
bool takeReadOutside();

// Convert an SVG basic shape (rect/circle/ellipse/line/polygon/polyline) or a
// <path> into path data ('d') in the element's local user units. Returns "" if
// `el` is not a basic shape or has no geometry. For <path> returns the `d`
// attribute directly.
std::string shapeToPathData(const dom::Element* el, float vpW = 0.0f, float vpH = 0.0f);

// Tight fill bounding box of a path 'd' string (geometry only, no stroke).
// Returns false when the path has no points.
bool pathBounds(const std::string& d, gfx::Rect& out);

// A computed-style value, or `fallback` (the SVG property's initial value)
// when the cascade left it unset. Inside a <use> instance (UseInstanceScope)
// an inherited property the instantiated element does not set itself comes
// from the <use>, as the instance's shadow tree inherits from it rather than
// from where the template sits (usually <defs>). "Sets itself" is read as an
// attribute or its style giving it one, or its value differing from its DOM
// parent's.
std::string styleOr(const dom::Element* el, const char* prop, const char* fallback);
float styleFloat(const dom::Element* el, const char* prop, float fallback);
// The same as a length, `%` of `refSize` (stroke-width, stroke-dashoffset).
float styleLength(const dom::Element* el, const char* prop, float refSize, float fallback);

// How `el` is stroked: its stroke-* properties, percentages of `diag`. With
// `path` the dashes are scaled by what `pathLength` says its length is.
gfx::Stroke strokeOf(const dom::Element* el, float diag, const gfx::Path* path = nullptr);

// While alive, `target`'s subtree paints as an instance of `use`. Scopes nest
// (a use inside a symbol); the innermost applies first. Per thread.
class UseInstanceScope {
public:
    UseInstanceScope(const dom::Element* target, const dom::Element* use);
    ~UseInstanceScope();
    UseInstanceScope(const UseInstanceScope&) = delete;
    UseInstanceScope& operator=(const UseInstanceScope&) = delete;
};

// The <use> that instantiates `target` in the innermost scope that does.
const dom::Element* instancedBy(const dom::Element* target);

// Conditional processing: requiredExtensions names none we have, and
// systemLanguage a language the user reads (navigator.language).
bool conditionsHold(const dom::Element* el);
void setUserLanguages(const std::string& commaSeparated);

// What is drawn depends on more than the <svg> (takeReadOutside).
void noteReadOutside();

// A color keyword/function, honoring `currentColor`. False for none or
// anything unparsable.
bool resolveColor(const std::string& v, const bromath::Color& current, bromath::Color& out);

// The element's `color`, the value currentColor names.
bromath::Color currentColorOf(const dom::Element* el);

// The id a `url(#id)` reference names (quotes and whitespace tolerated); ""
// when `v` is not one. `rest` (optional) receives what follows the `)`, the
// fallback a paint reference may carry.
std::string urlRef(const std::string& v, std::string* rest = nullptr);

// The element's href (SVG 2) or xlink:href.
const std::string& hrefOf(const dom::Element* el);

// The element an `href="#id"` names, through `root`'s ids; null otherwise.
const dom::Element* hrefTarget(const dom::Element* el, const dom::Element* root);

} // namespace bro::layout::svgcommon
