#pragma once

#include "gfx/geometry.h"

#include <bromath/color.h>

#include <functional>
#include <memory>
#include <string>

namespace bro::dom { class Element; }
namespace bro::gfx { struct Filter; }
namespace bro::render { class Renderer; struct DecodedImage; }

namespace bro::layout {

struct CssLengthContext;   // layout/css_shadow.h

// The pixels an <image href> names, or null (not loaded yet, broken, or not
// allowed): inline <svg> resolves through the page's image store, an SVG
// document shown as an image through its own data: URIs only.
using SvgImageResolver =
    std::function<std::shared_ptr<const render::DecodedImage>(const std::string& href)>;

// Paint an <svg> subtree into the content rect (x, y, w, h) by walking the
// DOM, resolving each element's cascaded SVG paint and emitting Renderer
// primitives: shapes with solid, gradient and pattern fills and strokes,
// markers, text (glyphs, or outlines when stroked, pattern- or gradient-
// filled, or on a textPath), <use> of elements and symbols, nested <svg>,
// <image>, clip-path, mask, SVG filters and CSS filter functions, opacity.
// This is bro's only SVG renderer: inline <svg> and SVG documents shown as
// images (layout/svg_image.h) both paint through it. Runs at record time
// (live DOM); the emitted commands replay DOM-free. With `stretch` the viewBox
// fills the rect, whatever the root's preserveAspectRatio says.
void paintSvgSubtree(render::Renderer* r, const dom::Element* svgRoot,
                     float x, float y, float w, float h,
                     const SvgImageResolver& images = {}, bool stretch = false);

// The <filter> with this id in the document of `from`, as it is now, of what
// `source` makes (null: of the layer it is given), for something `width` by
// `height` at the origin: a canvas's context. `source` when there is none.
std::shared_ptr<const gfx::Filter> svgFilterById(const dom::Element* from, const std::string& id, float width,
                                                 float height, std::shared_ptr<const gfx::Filter> source);

// Open a layer for every step of a `filter` value on an HTML element whose
// border box is `box`: its functions, and the <filter>s its url()s name, whose
// user space has its origin at the box's corner. What is drawn until as many
// restore()s as the answer says is filtered. A url() that names no <filter> is
// passed over.
int pushFilterLayers(render::Renderer* r, const dom::Element* el, const std::string& filter, const gfx::Rect& box,
                     const bromath::Color& currentColor, const CssLengthContext& lengths,
                     const SvgImageResolver& images = {});

} // namespace bro::layout
