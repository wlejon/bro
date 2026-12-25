// Masks (CSS Masking 1): the mask layers, laid out as a background's and put
// together by mask-composite, each read as alpha or luminance (mask-mode), and
// mask-border's nine-slice. The group they cover is open when these run.

#include "layout/draw_traversal_internal.h"

#include <css/value_functions.h>

#include <utility>

namespace bro::layout {

namespace {

using Style = htmlayout::css::ComputedStyle;

std::vector<std::string> layersOf(const Style& style, const char* name, const char* initial) {
    std::vector<std::string> out;
    const auto it = style.find(name);
    if (it != style.end())
        for (const std::string_view p : htmlayout::css::topLevelParts(it->second, ',')) out.emplace_back(p);
    if (out.empty() || out[0].empty()) out = {initial};
    return out;
}

bool isSet(const Style& style, const char* name) {
    const auto it = style.find(name);
    return it != style.end() && !it->second.empty() && it->second != "none";
}

// What is not covered in place of what is, inside (x, y, w, h).
void saveInverted(render::Renderer& r, float x, float y, float w, float h) {
    static constexpr float kInvert[20] = {0, 0, 0, 0, 0,  0, 0, 0, 0, 0,  0, 0, 0, 0, 0,  0, 0, 0, -1, 1};
    render::SvgFilterPrimitive p;
    p.kind = render::SvgFilterPrimitive::Kind::ColorMatrix;
    p.linearRGB = false;
    p.x = x; p.y = y; p.w = w; p.h = h;
    p.dataLen = 20;
    r.saveLayerWithSvgFilter({&p, 1}, kInvert, x, y, w, h);
}

}  // namespace

void DrawTraversal::paintMaskImage(const Style& style, const htmlayout::layout::LayoutBox& box, float x, float y, float w,
                                   float h) {
    const PaintFont font(style);
    const auto copy = [&](Style& to, const char* from, const char* as) {
        const auto it = style.find(from);
        if (it != style.end()) to[as] = it->second;
    };

    if (isSet(style, "mask-image")) {
        const auto images = layersOf(style, "mask-image", "none"), sizes = layersOf(style, "mask-size", "auto"),
                   positions = layersOf(style, "mask-position", "0% 0%"), repeats = layersOf(style, "mask-repeat", "repeat"),
                   origins = layersOf(style, "mask-origin", "border-box"), clips = layersOf(style, "mask-clip", "border-box"),
                   modes = layersOf(style, "mask-mode", "match-source"), composites = layersOf(style, "mask-composite", "add");
        const auto drawLayer = [&](size_t i) {
            Style layer;
            layer["background-image"] = images[i];
            layer["background-size"] = sizes[i % sizes.size()];
            layer["background-position"] = positions[i % positions.size()];
            layer["background-repeat"] = repeats[i % repeats.size()];
            layer["background-origin"] = origins[i % origins.size()];
            layer["background-clip"] = clips[i % clips.size()];
            copy(layer, "image-rendering", "image-rendering");
            copy(layer, "color", "color");
            const bool luminance = modes[i % modes.size()] == "luminance";
            if (luminance) {
                renderer_->saveLayerAlpha(255);
                renderer_->fillRect(x, y, w, h, cfromColor8({255, 255, 255, 255}));
                renderer_->saveLayerMask(render::MaskMode::Luminance);
            }
            drawBackground(PaintBox{layer, box, nullptr, nullptr}, x, y, w, h);
            if (luminance) { renderer_->restore(); renderer_->restore(); }
        };
        // The layers from `i` down, as one coverage: each by its operator over
        // what those under it make.
        const auto drawFrom = [&](const auto& self, size_t i) -> void {
            const std::string& op = composites[i % composites.size()];
            if (i + 1 == images.size()) { drawLayer(i); return; }
            const auto under = [&] { self(self, i + 1); };
            const auto own = [&] { drawLayer(i); };
            const auto less = [&](const auto& what, const auto& without) {
                what();
                renderer_->saveLayerMask(render::MaskMode::Alpha);
                saveInverted(*renderer_, x, y, w, h);
                without();
                renderer_->restore();
                renderer_->restore();
            };
            if (op == "intersect") {
                renderer_->saveLayerAlpha(255);
                under();
                renderer_->saveLayerMask(render::MaskMode::Alpha);
                own();
                renderer_->restore();
                renderer_->restore();
            } else if (op == "subtract") {
                renderer_->saveLayerAlpha(255);
                less(own, under);
                renderer_->restore();
            } else if (op == "exclude") {
                renderer_->saveLayerAlpha(255);
                less(own, under);
                renderer_->restore();
                renderer_->saveLayerWithBlend(render::BlendMode::PlusLighter);
                less(under, own);
                renderer_->restore();
            } else {
                under();
                own();
            }
        };
        renderer_->saveLayerMask(render::MaskMode::Alpha);
        drawFrom(drawFrom, 0);
        renderer_->restore();
    }

    if (isSet(style, "mask-border-source")) {
        Style border;
        border["border-image-slice"] = "0";
        border["border-image-width"] = "auto";
        copy(border, "mask-border-source", "border-image-source");
        copy(border, "mask-border-slice", "border-image-slice");
        copy(border, "mask-border-width", "border-image-width");
        copy(border, "mask-border-outset", "border-image-outset");
        copy(border, "mask-border-repeat", "border-image-repeat");
        copy(border, "image-rendering", "image-rendering");
        copy(border, "color", "color");
        const auto mode = style.find("mask-border-mode");
        const bool luminance = mode != style.end() && mode->second == "luminance";
        renderer_->saveLayerMask(luminance ? render::MaskMode::Luminance : render::MaskMode::Alpha);
        // (An image that is still coming masks nothing out.)
        if (!drawBorderImage(PaintBox{border, box, nullptr, nullptr}, x, y, w, h))
            renderer_->fillRect(x, y, w, h, cfromColor8({255, 255, 255, 255}));
        renderer_->restore();
    }
    renderer_->restore();  // the group they mask
}

}  // namespace bro::layout
