// Backgrounds: background-color plus the layered background-image list, url()
// images and gradients alike placed by size / position / repeat, clipped by
// background-clip, mixed by background-blend-mode. (Masks are the same layers:
// draw_traversal_mask.cpp.)

#include "layout/draw_traversal_internal.h"
#include "layout/css_gradient.h"
#include "layout/css_shape.h"
#include "layout/svg_image.h"
#include "dom/anchor_follow.h"
#include "render/image_store.h"

#include <css/value_functions.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace bro::layout {

namespace {

std::vector<std::string> partsOf(const std::string& value, char separator) {
    std::vector<std::string> out;
    for (const std::string_view p : htmlayout::css::topLevelParts(value, separator))
        if (separator != ' ' || !p.empty()) out.emplace_back(p);
    return out;
}

// Where a layer's images stand along one axis: `count` of `size` at `first`
// and every `step` after it.
struct TileRun { float first, size, step; int count; };

// `position` and `area` are the place of the first image and the extent it is
// placed in, `from` and `length` the stretch that is painted.
TileRun runOf(const std::string& repeat, float size, float position, float areaFrom, float area, float from, float length) {
    if (repeat == "no-repeat") return {position, size, size, 1};
    float step = size;
    if (repeat == "space") {
        const float n = std::floor(area / size + 1e-3f);
        if (n < 2) return {position, size, size, 1};
        step = (area - size) / (n - 1);
        position = areaFrom;
    }
    const float before = std::ceil((position - from) / step - 1e-3f);
    const float first = position - before * step;
    const float n = std::ceil((from + length - first) / step - 1e-3f);
    return {first, size, step, std::isfinite(n) ? static_cast<int>(std::clamp(n, 0.0f, 4096.0f)) : 0};
}

}  // namespace

std::string withCurrentColor(std::string value, const htmlayout::css::ComputedStyle& style) {
    constexpr std::string_view kWord = "currentcolor";
    const auto it = style.find("color");
    const std::string color = it == style.end() || it->second.empty() ? "black" : it->second;
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    for (size_t at = 0; at + kWord.size() <= value.size(); ++at) {
        if (!std::equal(kWord.begin(), kWord.end(), value.begin() + static_cast<std::ptrdiff_t>(at),
                        [&](char a, char b) { return a == lower(b); })) continue;
        value.replace(at, kWord.size(), color);
        at += color.size();
    }
    return value;
}

void DrawTraversal::drawBackground(const PaintBox& pb, float bx, float by, float bw, float bh) {
    auto& style = pb.style;
    render::Radii radii = getRadii(style, bw, bh);
    const bool rounded = !radii.isZero();
    const bool shaped = rounded && hasCornerShape(style, radii);

    // The box background-clip or background-origin names: the border box less the
    // border, less the padding too. The root's covers the viewport and has none.
    struct Area { float x, y, w, h; render::Radii radii; };
    const std::string tag = pb.elem ? pb.elem->tagName() : std::string();
    const bool viewport = tag == "html" || tag == "HTML" || tag == "body" || tag == "BODY";
    const auto area = [&](const std::string& box) {
        Area a{bx, by, bw, bh, radii};
        const bool content = box == "content-box";
        if (viewport || (!content && box != "padding-box")) return a;
        const auto& b = pb.box.border;
        const auto& p = pb.box.padding;
        const float l = b.left + (content ? p.left : 0), t = b.top + (content ? p.top : 0);
        const float rt = b.right + (content ? p.right : 0), bt = b.bottom + (content ? p.bottom : 0);
        a.x += l; a.y += t;
        a.w = std::max(0.0f, a.w - l - rt); a.h = std::max(0.0f, a.h - t - bt);
        const float dx[4] = {l, rt, rt, l}, dy[4] = {t, t, bt, bt};  // TL, TR, BR, BL
        for (int i = 0; i < 4; ++i) { a.radii.x[i] = std::max(0.0f, radii.x[i] - dx[i]); a.radii.y[i] = std::max(0.0f, radii.y[i] - dy[i]); }
        return a;
    };
    // Clip to what background-clip leaves of the box (between save and restore).
    const auto clipTo = [&](const std::string& clip, const Area& a) {
        if (clip == "border-area" && !viewport) {
            const Area in = area("padding-box");
            renderer_->clipSvgPath(cornerShapePath(style, bx, by, bw, bh, radii) +
                                       cornerShapePath(style, in.x, in.y, in.w, in.h, in.radii),
                                   render::PathFillRule::EvenOdd);
        } else if (shaped) {
            renderer_->clipSvgPath(cornerShapePath(style, a.x, a.y, a.w, a.h, a.radii), render::PathFillRule::NonZero);
        } else if (rounded) {
            renderer_->setClipRRect(a.x, a.y, a.w, a.h, a.radii);
        } else {
            renderer_->setClip(a.x, a.y, a.w, a.h);
        }
    };
    // background-clip: text: what `paint` draws shows through the glyphs only.
    const auto throughText = [&](bool text, const auto& paint) {
        if (!text) { paint(); return; }
        if (maskText_ || !pb.host) return;
        renderer_->saveLayerAlpha(255);
        paint();
        renderer_->saveLayerMask(render::MaskMode::Alpha);
        const auto& box = pb.box;
        const float cx = bx + box.border.left + box.padding.left, cy = by + box.border.top + box.padding.top;
        if (pb.elem) {
            paintTextMask(pb.elem, cx, cy);
        } else {
            const bool was = std::exchange(maskText_, true);
            const dom::AbsolutePoint drawn = dom::anchorOffset(box);   // drawPseudo adds it
            drawPseudo(pb.host, &box == &pb.host->pseudoBox("before") ? "before" : "after",
                       cx - box.contentRect.x - drawn.x, cy - box.contentRect.y - drawn.y);
            maskText_ = was;
        }
        renderer_->restore();
        renderer_->restore();
    };

    // The values a property has for the layers, a short list starting over.
    const auto layered = [&](const char* name, const char* initial) {
        const auto it = style.find(name);
        if (it == style.end() || it->second.empty()) return std::vector<std::string>{initial};
        return partsOf(it->second, ',');
    };

    auto imgIt = style.find("background-image");
    const bool hasImages = imgIt != style.end() && !imgIt->second.empty() && imgIt->second != "none";
    const std::vector<std::string> images = hasImages ? partsOf(imgIt->second, ',') : std::vector<std::string>{};
    const auto clips = layered("background-clip", "border-box");

    // The colour, in the box of the last layer.
    auto bgIt = style.find("background-color");
    if (bromath::Color c; bgIt != style.end() && !bgIt->second.empty() && tryParseColor(bgIt->second, c) && c.a > 0) {
        const std::string& clip = clips[(images.empty() ? 0 : images.size() - 1) % clips.size()];
        const Area a = area(clip);
        throughText(clip == "text", [&] {
            if (shaped || (clip == "border-area" && !viewport)) {
                renderer_->save();
                clipTo(clip, a);
                renderer_->fillRect(a.x, a.y, a.w, a.h, c);
                renderer_->restore();
            } else if (rounded) {
                renderer_->fillRoundRectRadii(a.x, a.y, a.w, a.h, a.radii, c);
            } else {
                renderer_->fillRect(a.x, a.y, a.w, a.h, c);
            }
        });
    }
    if (images.empty()) return;

    const auto origins = layered("background-origin", "padding-box");
    const auto positions = layered("background-position", "0% 0%");
    const auto sizes = layered("background-size", "auto");
    const auto repeats = layered("background-repeat", "repeat");
    const auto blends = layered("background-blend-mode", "normal");

    // From last to first: the first listed is on top.
    for (size_t li = images.size(); li-- > 0;) {
        const std::string& image = images[li];

        // What draws the image into a rectangle, and its own size: 0 where it
        // has none, a gradient's always.
        std::function<void(float, float, float, float)> draw;
        float ownW = 0, ownH = 0;
        CssGradient gradient;
        if (image.compare(0, 4, "url(") == 0) {
            const size_t end = image.rfind(')');
            if (end == std::string::npos || end <= 4) continue;
            std::string url(htmlayout::css::trimmed(std::string_view(image).substr(4, end - 4)));
            if (url.size() > 1 && (url.front() == '"' || url.front() == '\'')) url = url.substr(1, url.size() - 2);
            // Decoded off the page thread; nothing paints until it lands.
            auto pic = paintImage(url, styleImageOriented(style), pb.elem);
            if (!pic || (pic->isSvg ? pic->svgMarkup.empty() : pic->rgba.empty())) continue;
            ownW = static_cast<float>(pic->width);
            ownH = static_cast<float>(pic->height);
            if (pic->isSvg) {
                draw = [this, pic](float x, float y, float w, float h) {
                    if (paintSvgImage(renderer_, *pic, x, y, w, h)) noteVolatile(SpanMiss::AnimatedImage);
                };
            } else {
                draw = [this, pic, pixels = render::pictureOf(pic), sampling = styleImageSampling(style)](
                           float x, float y, float w, float h) {
                    renderer_->drawPicture(pixels, 0, 0, static_cast<float>(pic->width), static_cast<float>(pic->height),
                                           x, y, w, h, sampling);
                };
            }
        } else if (CssGradient::parse(withCurrentColor(image, style), gradient)) {
            draw = [this, &gradient](float x, float y, float w, float h) { gradient.fill(*renderer_, x, y, w, h); };
        } else {
            continue;
        }

        // Painted into one box, placed and sized against the other.
        const std::string& clip = clips[li % clips.size()];
        const Area painted = area(clip), placed = area(origins[li % origins.size()]);
        if (!(painted.w > 0) || !(painted.h > 0)) continue;

        float w = ownW > 0 ? ownW : placed.w, h = ownH > 0 ? ownH : placed.h;
        const bool ratio = ownW > 0 && ownH > 0;
        const std::vector<std::string> size = partsOf(sizes[li % sizes.size()], ' ');
        bool autoW = true, autoH = true;
        if (!size.empty() && (size[0] == "cover" || size[0] == "contain")) {
            const float across = ratio ? placed.w / ownW : 1, down = ratio ? placed.h / ownH : 1;
            const float scale = size[0] == "cover" ? std::max(across, down) : std::min(across, down);
            w = ratio ? ownW * scale : placed.w;
            h = ratio ? ownH * scale : placed.h;
        } else if (!size.empty()) {
            autoW = size[0] == "auto";
            autoH = size.size() < 2 || size[1] == "auto";
            if (!autoW) w = parseLengthPx(size[0], placed.w);
            if (!autoH) h = parseLengthPx(size[1], placed.h);
            if (autoH && !autoW && ratio) h = w * ownH / ownW;
            if (autoW && !autoH && ratio) w = h * ownW / ownH;
        }
        if (!std::isfinite(w) || !std::isfinite(h) || w <= 0 || h <= 0) continue;

        std::vector<std::string> repeat = partsOf(repeats[li % repeats.size()], ' ');
        if (repeat.empty()) repeat = {"repeat"};
        if (repeat.size() < 2) {
            const std::string one = repeat[0];
            if (one == "repeat-x") repeat = {"repeat", "no-repeat"};
            else if (one == "repeat-y") repeat = {"no-repeat", "repeat"};
            else repeat = {one, one};
        }
        // round: as many as come nearest to fitting, scaled so they do.
        const bool roundX = repeat[0] == "round", roundY = repeat[1] == "round";
        const auto fitted = [](float whole, float one) { return whole / std::max(1.0f, std::round(whole / one)); };
        if (roundX && placed.w > 0) {
            const float was = std::exchange(w, fitted(placed.w, w));
            if (ratio && autoH && !roundY) h *= w / was;
        }
        if (roundY && placed.h > 0) {
            const float was = std::exchange(h, fitted(placed.h, h));
            if (ratio && autoW && !roundX) w *= h / was;
        }

        const render::PointF at = cssPosition(partsOf(positions[li % positions.size()], ' '), placed.w - w, placed.h - h);
        const TileRun across =runOf(repeat[0], w, placed.x + at.x, placed.x, placed.w, painted.x, painted.w);
        const TileRun down =runOf(repeat[1], h, placed.y + at.y, placed.y, placed.h, painted.y, painted.h);

        // A mode other than normal mixes the layer with those under it and the
        // colour: its paint is a group.
        const render::BlendMode blend = parseBlendMode(blends[li % blends.size()]);
        const bool inside = across.count == 1 && down.count == 1 && across.first >= painted.x - 1e-3f &&
                            down.first >= painted.y - 1e-3f && across.first + w <= painted.x + painted.w + 1e-3f &&
                            down.first + h <= painted.y + painted.h + 1e-3f;
        throughText(clip == "text", [&] {
            if (blend != render::BlendMode::Normal) renderer_->saveLayerWithBlend(blend);
            const bool clipped = rounded || !inside || clip == "border-area";
            if (clipped) { renderer_->save(); clipTo(clip, painted); }
            int drawn = 0;
            for (int row = 0; row < down.count && drawn < 4096; ++row)
                for (int column = 0; column < across.count && drawn < 4096; ++column, ++drawn)
                    draw(across.first + static_cast<float>(column) * across.step,
                         down.first + static_cast<float>(row) * down.step, w, h);
            if (clipped) renderer_->restore();
            if (blend != render::BlendMode::Normal) renderer_->restore();
        });
    }
}

} // namespace bro::layout
