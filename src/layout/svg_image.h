#pragma once

#include <cstddef>
#include <string>

namespace bro::render { class Renderer; struct DecodedImage; }

namespace bro::layout {

// SVG documents shown as images: `<img src="*.svg">`, CSS url() images, an
// <image> inside an SVG, and every consumer that rasterizes one
// (render/svg_image.h). The markup is parsed as XML into a detached
// bro::dom document (the DOMParser path), its styles cascaded, and its <svg>
// painted by the same traversal as inline SVG (layout/svg_paint.h), scaled
// into the box: the root's own width/height give way to the box, and a
// document without a viewBox gets one spanning its intrinsic size. As in
// browsers, the document loads nothing: its <image>s show data: URIs only.

// Paint a decoded SVG image (its `svgMarkup`) into (x, y, w, h). The parsed
// document is kept per image (by its pixels id), so repaints do not reparse;
// into a RecordingRenderer, so are the commands painted at a size, replayed
// as a span (Cmd_ReplaySpan) where the image is drawn again. True when the
// image has SVG animations: it is shown at the animated images' clock, asks for
// its own next frame (render::scheduleImageRepaint), and what drew it must be
// recorded again then.
// `stretch`: its viewBox fills the box, whatever its root's preserveAspectRatio.
bool paintSvgImage(render::Renderer* r, const render::DecodedImage& img,
                   float x, float y, float w, float h, bool stretch = false);

// The same fitted into the box as the `preserveAspectRatio` of an <image> or
// <feImage> asks, by the size the document has of its own. The root's own does
// not count then (SVG 2, the image element).
bool paintSvgImageFitted(render::Renderer* r, const render::DecodedImage& img,
                         float x, float y, float w, float h, const std::string& preserveAspectRatio);

// Install the painter render's SVG rasterizer calls (render::setSvgPainter).
// Once at engine startup, before any image decodes.
void installSvgImagePainter();

} // namespace bro::layout
