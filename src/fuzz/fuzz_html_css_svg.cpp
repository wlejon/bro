// Fuzz harness for bro's untrusted HTML + CSS + Layout + XML/SVG pipeline:
// gumbo HTML parse -> htmlayout CSS cascade -> Document::performLayout ->
// XML/SVG DOMParser -> svgChildBoundingClientRect / svgElementBBox / paintSvgSubtree.

#include "fuzz_driver.h"

#include "dom/document.h"
#include "layout/draw_traversal.h"
#include "layout/skia_text_metrics.h"
#include "layout/svg_geometry.h"
#include "layout/svg_paint.h"
#include "render/raster_renderer.h"

#include <algorithm>
#include <string>
#include <vector>

namespace {

void walkSvgGeometry(const bro::dom::Element* el, bro::render::Renderer* r, int depth = 0) {
    if (!el || depth > 64) return;
    bro::dom::AbsoluteRect rect{};
    (void)bro::layout::svgChildBoundingClientRect(el, rect, r);
    float bbox[4]{};
    (void)bro::layout::svgElementBBox(el, bbox, r);
    double ctm[6]{};
    (void)bro::layout::svgElementCTM(el, false, ctm);
    for (const auto* ch : el->children()) {
        if (const auto* ce = dynamic_cast<const bro::dom::Element*>(ch)) {
            walkSvgGeometry(ce, r, depth + 1);
        }
    }
}

bro::render::RasterRenderer& sharedRaster() {
    static bro::render::RasterRenderer r;
    return r;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0) return 0;
    const size_t clamped = std::min<size_t>(size, 16384);
    const std::string input(reinterpret_cast<const char*>(data), clamped);
    const uint8_t mode = data[0] % 3u;

    auto& raster = sharedRaster();
    bro::layout::SkiaTextMetrics metrics(&raster);

    if (mode == 0) {
        // Split payload into CSS + HTML and run full parse -> cascade -> layout.
        const size_t split = clamped / 3;
        const std::string css = input.substr(0, split);
        const std::string html = input.substr(split);
        bro::dom::Document doc(bro::dom::Document::Unlisted{});
        doc.parse(html, css);
        doc.resolveStyles();
        doc.performLayout(256.0f, 256.0f, metrics);
        if (auto* root = doc.documentElement()) {
            bro::layout::DrawTraversal dt(&raster);
            raster.beginFrame(256, 256);
            dt.draw(root, 0.0f, 0.0f, 256, 256);
            raster.endFrame();
        }
    } else if (mode == 1) {
        // Parse as XML/SVG and exercise SVG geometry + RasterRenderer paint.
        bro::dom::Document doc(bro::dom::Document::Unlisted{});
        doc.parseXml(input);
        doc.resolveStyles();
        if (auto* root = doc.documentElement()) {
            walkSvgGeometry(root, &raster);
            raster.beginFrame(128, 128);
            bro::layout::paintSvgSubtree(&raster, root, 0.0f, 0.0f, 128.0f, 128.0f);
            raster.endFrame();
        }
    } else {
        // Wrap payload inside an inline <svg> + <style> in HTML.
        bro::dom::Document doc(bro::dom::Document::Unlisted{});
        doc.parse("<!doctype html><style>" + input.substr(0, clamped / 2) +
                  "</style><div><svg viewBox='0 0 100 100'>" + input + "</svg></div>");
        doc.resolveStyles();
        doc.performLayout(256.0f, 256.0f, metrics);
        if (auto* root = doc.documentElement()) {
            walkSvgGeometry(root, &raster);
            bro::layout::DrawTraversal dt(&raster);
            raster.beginFrame(256, 256);
            dt.draw(root, 0.0f, 0.0f, 256, 256);
            raster.endFrame();
        }
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        "div { display: flex; grid-template-columns: repeat(3, 1fr); transform: rotate(45deg); }<div class='a'><span>hi</span></div>",
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100'><defs><linearGradient id='g'><stop offset='0%' stop-color='red'/><stop offset='100%' stop-color='blue'/></linearGradient><clipPath id='c'><circle cx='50' cy='50' r='40'/></clipPath></defs><path d='M10 10 C 20 20, 40 20, 50 10 A 10 10 0 1 1 80 80 Z' fill='url(#g)' clip-path='url(#c)'/><use href='#g'/><text x='5' y='50'>abc</text></svg>",
        "<svg viewBox='0 0 0 0'><g id='loop'><use href='#loop'/></g><path d='M0 0 A 1e30 1e30 0 1 0 1 1 L NaN Infinity'/></svg>",
        "body{width:calc(100% / 0);font-size:999999px;border-radius:50% / 100%}<table><tr><td colspan='9999'>x</td></tr></table>",
        "@media (min-width: 10px) { :is(.a, .b:not(:has(> div))) { background: radial-gradient(ellipse at 50% 50%, #f00, #00f); } }",
        "<?xml version='1.0'?><svg><filter id='f'><feGaussianBlur stdDeviation='99999'/><feColorMatrix values='1 0 0 0 0'/></filter><rect width='50' height='50' filter='url(#f)'/></svg>",
    };
    return bro::fuzz::runStandalone("bro_fuzz_html_css_svg", argc, argv, seeds, 1000, 4096);
}
#endif
