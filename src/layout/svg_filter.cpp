// SVG <filter> → render::SvgFilterPrimitive graph, resolved to the filtered
// element's user space. The backend builds its image filters from it
// (render/filter_chain.h, BuildSvgFilterGraph).

#include "layout/svg_paint_internal.h"
#include "layout/draw_traversal_internal.h"   // parseCSSFilter
#include "layout/svg_common.h"
#include "layout/svg_image.h"
#include "dom/element.h"
#include "render/filter_chain.h"
#include "render/image_store.h"
#include "render/raster_renderer.h"


#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::layout {

using namespace svgcommon;
using render::SvgFilterPrimitive;
using Kind = render::SvgFilterPrimitive::Kind;

namespace {

// A filter property (flood-color and so on) by the cascade, which knows its
// presentation attribute; by the attribute where nothing was cascaded.
std::string propOf(const dom::Element* el, const char* name, const char* fallback) {
    const std::string styled = styleOr(el, name, "");
    if (!styled.empty()) return styled;
    const std::string& a = attrOf(el, name);
    return a.empty() ? fallback : a;
}

float numAttr(const dom::Element* el, const char* name, float def) {
    return attrFloat(el, name, def);
}

// "a" or "a b" → (a, b).
void numPair(const dom::Element* el, const char* name, float def, float& a, float& b) {
    std::vector<float> v = parseNumberList(attrOf(el, name));
    a = v.empty() ? def : v[0];
    b = v.size() > 1 ? v[1] : a;
}

render::BlendMode blendModeOf(const std::string& m) {
    using B = render::BlendMode;
    if (m == "multiply") return B::Multiply;
    if (m == "screen") return B::Screen;
    if (m == "overlay") return B::Overlay;
    if (m == "darken") return B::Darken;
    if (m == "lighten") return B::Lighten;
    if (m == "color-dodge") return B::ColorDodge;
    if (m == "color-burn") return B::ColorBurn;
    if (m == "hard-light") return B::HardLight;
    if (m == "soft-light") return B::SoftLight;
    if (m == "difference") return B::Difference;
    if (m == "exclusion") return B::Exclusion;
    if (m == "hue") return B::Hue;
    if (m == "saturation") return B::Saturation;
    if (m == "color") return B::Color;
    if (m == "luminosity") return B::Luminosity;
    return B::Normal;
}

uint8_t channelOf(const std::string& c) {
    if (c == "R") return 0;
    if (c == "G") return 1;
    if (c == "B") return 2;
    return 3;
}

bromath::Color colorProp(const dom::Element* el, const char* colorName, const char* opacityName,
                         const char* fallback) {
    bromath::Color c{0, 0, 0, 1};
    resolveColor(propOf(el, colorName, fallback), currentColorOf(el), c);
    if (opacityName) {
        const std::string o = propOf(el, opacityName, "1");
        char* end = nullptr;
        float f = std::strtof(o.c_str(), &end);
        if (end != o.c_str()) {
            if (*end == '%') f /= 100.0f;
            c.a *= std::clamp(f, 0.0f, 1.0f);
        }
    }
    return c;
}

constexpr int kMaxSide = 1024;   // of the pixels an <feImage> becomes

bool packRgbaToFloats(const uint8_t* rgba, int w, int h,
                      SvgFilterPrimitive& p, std::vector<float>& data,
                      float dstX, float dstY, float dstW, float dstH) {
    if (!rgba || w <= 0 || h <= 0 || dstW <= 0 || dstH <= 0) return false;
    int outW = w, outH = h;
    std::vector<uint8_t> resampled;
    const uint8_t* src = rgba;
    if (w > kMaxSide || h > kMaxSide) {
        const float s = std::min(static_cast<float>(kMaxSide) / static_cast<float>(w),
                                 static_cast<float>(kMaxSide) / static_cast<float>(h));
        outW = std::max(1, static_cast<int>(std::lround(w * s)));
        outH = std::max(1, static_cast<int>(std::lround(h * s)));
        resampled.resize(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4);
        // Each pixel is the mean of those it stands for.
        for (int y = 0; y < outH; ++y) {
            const int y0 = static_cast<int>(int64_t(y) * h / outH);
            const int y1 = std::max(y0 + 1, static_cast<int>(int64_t(y + 1) * h / outH));
            for (int x = 0; x < outW; ++x) {
                const int x0 = static_cast<int>(int64_t(x) * w / outW);
                const int x1 = std::max(x0 + 1, static_cast<int>(int64_t(x + 1) * w / outW));
                uint64_t sum[4] = {0, 0, 0, 0};
                for (int v = y0; v < y1; ++v) {
                    const uint8_t* sp = rgba + (static_cast<size_t>(v) * w + x0) * 4;
                    for (int u = x0; u < x1; ++u, sp += 4) {
                        for (int k = 0; k < 3; ++k) sum[k] += uint64_t(sp[k]) * sp[3];
                        sum[3] += sp[3];
                    }
                }
                uint8_t* dp = resampled.data() + (static_cast<size_t>(y) * outW + x) * 4;
                const uint64_t count = uint64_t(x1 - x0) * uint64_t(y1 - y0);
                for (int k = 0; k < 3; ++k) dp[k] = sum[3] ? static_cast<uint8_t>((sum[k] + sum[3] / 2) / sum[3]) : 0;
                dp[3] = static_cast<uint8_t>((sum[3] + count / 2) / count);
            }
        }
        src = resampled.data();
    }
    p.kind = Kind::Image;
    p.p[0] = dstX;
    p.p[1] = dstY;
    p.p[2] = dstW;
    p.p[3] = dstH;
    p.p[4] = static_cast<float>(outW);
    p.p[5] = static_cast<float>(outH);
    p.dataOffset = static_cast<uint32_t>(data.size());
    const size_t n = static_cast<size_t>(outW) * static_cast<size_t>(outH);
    data.reserve(data.size() + n * 2);
    for (size_t i = 0; i < n; ++i) {
        const uint16_t rg = static_cast<uint16_t>(src[i * 4 + 0]) |
                            (static_cast<uint16_t>(src[i * 4 + 1]) << 8);
        const uint16_t ba = static_cast<uint16_t>(src[i * 4 + 2]) |
                            (static_cast<uint16_t>(src[i * 4 + 3]) << 8);
        data.push_back(static_cast<float>(rg));
        data.push_back(static_cast<float>(ba));
    }
    p.dataLen = static_cast<uint32_t>(data.size() - p.dataOffset);
    return true;
}

} // namespace

static bool buildReferenced(const SvgPaintCtx& ctx, const std::string& id, const gfx::Rect& bbox,
                            std::vector<SvgFilterPrimitive>& prims, std::vector<float>& data,
                            gfx::Rect& region) {
    const dom::Element* filter = id.empty() ? nullptr : findById(ctx.root, id);
    if (!filter || lower(filter->tagName()) != "filter") return false;

    // The filter region: objectBoundingBox fractions (default -10% / 120%)
    // or user-space lengths.
    const bool obb = attrOf(filter, "filterUnits") != "userSpaceOnUse";
    auto regionLen = [&](const char* n, const char* def, float bbStart, float bbSize, float vp) {
        const float ref = obb ? 1.0f : vp;
        const float f = lengthOf(attrOf(filter, n), filter, ref, lengthOf(def, filter, ref));
        return obb ? bbStart + f * bbSize : f;
    };
    const float rx = regionLen("x", "-10%", bbox.left, bbox.width(), ctx.vpW);
    const float ry = regionLen("y", "-10%", bbox.top, bbox.height(), ctx.vpH);
    const float rw = regionLen("width", "120%", 0, bbox.width(), ctx.vpW);
    const float rh = regionLen("height", "120%", 0, bbox.height(), ctx.vpH);
    region = gfx::Rect::xywh(rx, ry, rw, rh);
    prims.clear();
    data.clear();
    // An objectBoundingBox filter on geometry with no area has no region:
    // the element is not rendered.
    if (obb && (bbox.width() <= 0 || bbox.height() <= 0)) { region = gfx::Rect{}; return true; }
    if (!(rw > 0) || !(rh > 0)) { region = gfx::Rect{}; return true; }

    const bool primObb = attrOf(filter, "primitiveUnits") == "objectBoundingBox";
    // A length in primitive units, along x / y.
    auto plx = [&](float v) { return primObb ? v * bbox.width() : v; };
    auto ply = [&](float v) { return primObb ? v * bbox.height() : v; };

    const std::string filterSpace = propOf(filter, "color-interpolation-filters", "linearRGB");
    std::unordered_map<std::string, int16_t> results;

    auto inputOf = [&](const dom::Element* fe, const char* name) -> int16_t {
        const std::string& v = attrOf(fe, name);
        if (v == "SourceGraphic") return SvgFilterPrimitive::kSourceGraphic;
        if (v == "SourceAlpha") return SvgFilterPrimitive::kSourceAlpha;
        if (!v.empty()) {
            auto it = results.find(v);
            if (it != results.end()) return it->second;
            // BackgroundImage / FillPaint / StrokePaint and unknown names:
            // browsers give the source graphic or nothing; the source.
            if (v != "BackgroundImage" && v != "BackgroundAlpha" && v != "FillPaint" && v != "StrokePaint")
                return prims.empty() ? SvgFilterPrimitive::kSourceGraphic
                                     : static_cast<int16_t>(prims.size() - 1);
            return SvgFilterPrimitive::kSourceGraphic;
        }
        return prims.empty() ? SvgFilterPrimitive::kSourceGraphic : static_cast<int16_t>(prims.size() - 1);
    };

    for (const dom::Element* fe : filter->children()) {
        if (prims.size() >= 256 || data.size() >= 8u * 1024u * 1024u) break;
        const std::string tag = lower(fe->tagName());
        if (tag.rfind("fe", 0) != 0) continue;
        SvgFilterPrimitive p;
        p.in = inputOf(fe, "in");
        p.in2 = inputOf(fe, "in2");
        p.linearRGB = lower(propOf(fe, "color-interpolation-filters", filterSpace.c_str())) != "srgb";

        // Subregion: the filter region, narrowed by any x/y/width/height.
        float sx = region.left, sy = region.top, sw = region.width(), sh = region.height();
        auto sub = [&](const char* n, float& out, float bbStart, float bbSize, float vp, bool isSize) {
            const std::string& v = attrOf(fe, n);
            if (v.empty()) return;
            const float f = lengthOf(v, fe, primObb ? 1.0f : vp, std::nanf(""));
            if (std::isnan(f)) return;
            out = primObb ? (isSize ? 0.0f : bbStart) + f * bbSize : f;
        };
        sub("x", sx, bbox.left, bbox.width(), ctx.vpW, false);
        sub("y", sy, bbox.top, bbox.height(), ctx.vpH, false);
        sub("width", sw, 0, bbox.width(), ctx.vpW, true);
        sub("height", sh, 0, bbox.height(), ctx.vpH, true);
        p.x = sx; p.y = sy; p.w = sw; p.h = sh;

        if (tag == "fegaussianblur") {
            p.kind = Kind::GaussianBlur;
            float a, b;
            numPair(fe, "stdDeviation", 0, a, b);
            p.p[0] = plx(a); p.p[1] = ply(b);
        } else if (tag == "feoffset") {
            p.kind = Kind::Offset;
            p.p[0] = plx(numAttr(fe, "dx", 0)); p.p[1] = ply(numAttr(fe, "dy", 0));
        } else if (tag == "fecolormatrix") {
            p.kind = Kind::ColorMatrix;
            const std::string type = attrOf(fe, "type");
            std::vector<float> v = parseNumberList(attrOf(fe, "values"));
            float m[20] = {1, 0, 0, 0, 0,  0, 1, 0, 0, 0,  0, 0, 1, 0, 0,  0, 0, 0, 1, 0};
            if (type == "saturate") render::SaturateMatrix(v.empty() ? 1.0f : v[0], m);
            else if (type == "hueRotate") render::HueRotateMatrix(v.empty() ? 0.0f : v[0], m);
            else if (type == "luminanceToAlpha") render::LuminanceToAlphaMatrix(m);
            else if (v.size() == 20) std::copy(v.begin(), v.end(), m);
            p.dataOffset = static_cast<uint32_t>(data.size());
            p.dataLen = 20;
            data.insert(data.end(), m, m + 20);
        } else if (tag == "feblend") {
            p.kind = Kind::Blend;
            p.mode = static_cast<uint8_t>(blendModeOf(attrOf(fe, "mode")));
        } else if (tag == "fecomposite") {
            p.kind = Kind::Composite;
            const std::string op = attrOf(fe, "operator");
            p.mode = op == "in" ? SvgFilterPrimitive::In
                   : op == "out" ? SvgFilterPrimitive::Out
                   : op == "atop" ? SvgFilterPrimitive::Atop
                   : op == "xor" ? SvgFilterPrimitive::Xor
                   : op == "arithmetic" ? SvgFilterPrimitive::Arithmetic
                                        : SvgFilterPrimitive::Over;
            p.p[0] = numAttr(fe, "k1", 0); p.p[1] = numAttr(fe, "k2", 0);
            p.p[2] = numAttr(fe, "k3", 0); p.p[3] = numAttr(fe, "k4", 0);
            if (op == "lighter") {   // the two added
                p.mode = SvgFilterPrimitive::Arithmetic;
                p.p[0] = 0; p.p[1] = 1; p.p[2] = 1; p.p[3] = 0;
            }
        } else if (tag == "feflood") {
            p.kind = Kind::Flood;
            p.color = colorProp(fe, "flood-color", "flood-opacity", "black");
        } else if (tag == "femerge") {
            p.kind = Kind::Merge;
            p.dataOffset = static_cast<uint32_t>(data.size());
            for (const dom::Element* node : fe->children()) {
                if (lower(node->tagName()) != "femergenode") continue;
                data.push_back(static_cast<float>(inputOf(node, "in")));
            }
            p.dataLen = static_cast<uint32_t>(data.size() - p.dataOffset);
        } else if (tag == "fedropshadow") {
            p.kind = Kind::DropShadow;
            p.p[0] = plx(numAttr(fe, "dx", 2)); p.p[1] = ply(numAttr(fe, "dy", 2));
            float a, b;
            numPair(fe, "stdDeviation", 2, a, b);
            p.p[2] = plx(a); p.p[3] = ply(b);
            p.color = colorProp(fe, "flood-color", "flood-opacity", "black");
        } else if (tag == "fecomponenttransfer") {
            p.kind = Kind::ComponentTransfer;
            p.dataOffset = static_cast<uint32_t>(data.size());
            const char* funcs[4] = {"fefuncr", "fefuncg", "fefuncb", "fefunca"};
            for (const char* fn : funcs) {
                const dom::Element* f = nullptr;
                for (const dom::Element* c : fe->children())
                    if (lower(c->tagName()) == fn) f = c;
                std::string type = f ? attrOf(f, "type") : std::string();
                if (type == "table" || type == "discrete") {
                    std::vector<float> tv = parseNumberList(attrOf(f, "tableValues"));
                    data.push_back(type == "table" ? 1.0f : 2.0f);
                    data.push_back(static_cast<float>(tv.size()));
                    data.insert(data.end(), tv.begin(), tv.end());
                } else if (type == "linear") {
                    data.insert(data.end(), {3.0f, 2.0f, numAttr(f, "slope", 1), numAttr(f, "intercept", 0)});
                } else if (type == "gamma") {
                    data.insert(data.end(), {4.0f, 3.0f, numAttr(f, "amplitude", 1), numAttr(f, "exponent", 1),
                                             numAttr(f, "offset", 0)});
                } else {
                    data.insert(data.end(), {0.0f, 0.0f});
                }
            }
            p.dataLen = static_cast<uint32_t>(data.size() - p.dataOffset);
        } else if (tag == "femorphology") {
            p.kind = Kind::Morphology;
            p.mode = attrOf(fe, "operator") == "dilate" ? 1 : 0;
            float a, b;
            numPair(fe, "radius", 0, a, b);
            if (a < 0 || b < 0) a = b = 0;   // no effect
            p.p[0] = plx(a); p.p[1] = ply(b);
        } else if (tag == "feturbulence") {
            p.kind = Kind::Turbulence;
            p.mode = attrOf(fe, "type") == "fractalNoise" ? 1 : 0;
            float a, b;
            numPair(fe, "baseFrequency", 0, a, b);
            p.p[0] = a; p.p[1] = b;
            p.p[2] = numAttr(fe, "numOctaves", 1);
            p.p[3] = numAttr(fe, "seed", 0);
            p.p[4] = attrOf(fe, "stitchTiles") == "stitch" ? 1.0f : 0.0f;
        } else if (tag == "fetile") {
            p.kind = Kind::Tile;
        } else if (tag == "fedisplacementmap") {
            p.kind = Kind::DisplacementMap;
            p.p[0] = plx(numAttr(fe, "scale", 0));
            p.mode = static_cast<uint8_t>(channelOf(attrOf(fe, "xChannelSelector")) |
                                          (channelOf(attrOf(fe, "yChannelSelector")) << 4));
        } else if (tag == "feconvolvematrix") {
            // Numbers that do not fit together leave the input as it is.
            p.kind = Kind::Passthrough;
            const std::vector<float> order = parseNumberList(attrOf(fe, "order"));
            const std::vector<float> kernel = parseNumberList(attrOf(fe, "kernelMatrix"));
            const float ox = order.empty() ? 3.0f : order[0], oy = order.size() > 1 ? order[1] : ox;
            const bool whole = ox >= 1 && oy >= 1 && ox <= 64 && oy <= 64 && ox == std::floor(ox) && oy == std::floor(oy);
            const float tx = std::floor(numAttr(fe, "targetX", std::floor(ox / 2)));
            const float ty = std::floor(numAttr(fe, "targetY", std::floor(oy / 2)));
            if (whole && kernel.size() == size_t(ox) * size_t(oy) && tx >= 0 && tx < ox && ty >= 0 && ty < oy) {
                float divisor = numAttr(fe, "divisor", 0);
                if (divisor == 0)
                    for (float k : kernel) divisor += k;
                if (divisor == 0) divisor = 1;
                p.kind = Kind::ConvolveMatrix;
                const float numbers[6] = {ox, oy, tx, ty, 1 / divisor, numAttr(fe, "bias", 0)};
                std::copy(numbers, numbers + 6, p.p);
                const std::string edges = attrOf(fe, "edgeMode");
                p.mode = static_cast<uint8_t>((edges == "wrap" ? 1 : edges == "none" ? 2 : 0) |
                                              (attrOf(fe, "preserveAlpha") == "true" ? 4 : 0));
                p.dataOffset = static_cast<uint32_t>(data.size());
                p.dataLen = static_cast<uint32_t>(kernel.size());
                data.insert(data.end(), kernel.begin(), kernel.end());
            }
        } else if (tag == "fediffuselighting" || tag == "fespecularlighting") {
            const bool spec = tag == "fespecularlighting";
            p.kind = spec ? Kind::SpecularLighting : Kind::DiffuseLighting;
            p.p[0] = numAttr(fe, "surfaceScale", 1);
            p.p[1] = numAttr(fe, spec ? "specularConstant" : "diffuseConstant", 1);
            p.p[2] = numAttr(fe, "specularExponent", 1);
            p.color = colorProp(fe, "lighting-color", nullptr, "white");
            bool lit = false;
            for (const dom::Element* l : fe->children()) {
                const std::string lt = lower(l->tagName());
                if (lt == "fedistantlight") {
                    p.lightKind = 0;
                    p.light[0] = numAttr(l, "azimuth", 0);
                    p.light[1] = numAttr(l, "elevation", 0);
                } else if (lt == "fepointlight" || lt == "fespotlight") {
                    p.lightKind = lt == "fepointlight" ? 1 : 2;
                    const char* names[6] = {"x", "y", "z", "pointsAtX", "pointsAtY", "pointsAtZ"};
                    const float deep = std::hypot(bbox.width(), bbox.height()) * 0.70710678f;
                    for (int k = 0; k < 6; ++k) {
                        const float v = numAttr(l, names[k], 0);
                        p.light[k] = !primObb     ? v
                                     : k % 3 == 0 ? bbox.left + v * bbox.width()
                                     : k % 3 == 1 ? bbox.top + v * bbox.height()
                                                  : v * deep;
                    }
                    p.light[6] = numAttr(l, "specularExponent", 1);
                    p.light[7] = numAttr(l, "limitingConeAngle", 0);
                } else {
                    continue;
                }
                lit = true;
                break;
            }
            if (!lit) {   // without a light, transparent black
                p.kind = Kind::Flood;
                p.color = bromath::Color{0, 0, 0, 0};
            }
        } else if (tag == "feimage") {
            p.kind = Kind::Flood;
            p.color = bromath::Color{0, 0, 0, 0};
            const dom::Element* target = hrefTarget(fe, ctx.root);
            const bool validBox = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.w) &&
                                  std::isfinite(p.h) && p.w > 0 && p.h > 0;
            // The part of the subregion that shows, as pixels: `draw` has its
            // origin at the subregion's corner.
            auto drawn = [&](auto&& draw) {
                const gfx::Rect seen = gfx::Rect::xywh(p.x, p.y, p.w, p.h).intersect(region);
                if (seen.empty()) return;
                const auto side = [](float length, float scale) {
                    return static_cast<int>(std::clamp(std::ceil(length * scale * 2.0f - 0.01f), 1.0f, static_cast<float>(kMaxSide)));
                };
                const int pw = side(seen.width(), std::hypot(ctx.ctm.a, ctx.ctm.b));
                const int ph = side(seen.height(), std::hypot(ctx.ctm.c, ctx.ctm.d));
                render::RasterRenderer rr;
                if (ctx.r) rr.setFontFaces(ctx.r->fontFaces());
                rr.beginFrame(pw, ph);
                rr.clear(bromath::Color{0, 0, 0, 0});
                rr.scale(static_cast<float>(pw) / seen.width(), static_cast<float>(ph) / seen.height());
                rr.translate(p.x - seen.left, p.y - seen.top);
                draw(rr);
                rr.endFrame();
                std::vector<uint8_t> px = rr.capturePixels();
                if (px.size() != size_t(pw) * size_t(ph) * 4) return;
                gfx::unpremultiply(px.data(), px.data(), px.size() / 4);
                packRgbaToFloats(px.data(), pw, ph, p, data, seen.left, seen.top, seen.width(), seen.height());
            };
            if (target && ctx.depth < SvgPaintCtx::kMaxDepth && ctx.visited < SvgPaintCtx::kMaxVisits && validBox) {
                // As a <use> of it at the subregion's corner.
                drawn([&](render::RasterRenderer& rr) {
                    if (primObb) rr.scale(bbox.width(), bbox.height());
                    SvgPaintCtx subCtx = ctx;
                    subCtx.r = &rr;
                    subCtx.depth = ctx.depth + 1;
                    if (lower(target->tagName()) == "symbol") {
                        const std::string& vb = attrOf(target, "viewBox");
                        if (!vb.empty()) {
                            const gfx::Matrix vm = viewportMatrix(p.w, p.h, vb, attrOf(target, "preserveAspectRatio"));
                            rr.concat(vm.a, vm.b, vm.c, vm.d, vm.e, vm.f);
                        }
                        for (const dom::Element* c : target->children()) svgPaintNode(subCtx, c);
                    } else {
                        svgPaintNode(subCtx, target);
                    }
                });
            } else if (!target && ctx.images && *ctx.images && validBox) {
                const std::string& href = hrefOf(fe);
                std::shared_ptr<const render::DecodedImage> img = href.empty() ? nullptr : (*ctx.images)(href);
                if (img) {
                    if (img->isSvg) {
                        drawn([&](render::RasterRenderer& rr) {
                            if (paintSvgImageFitted(&rr, *img, 0, 0, p.w, p.h, attrOf(fe, "preserveAspectRatio")))
                                noteReadOutside();   // it moves
                        });
                    } else if (!img->rgba.empty() && img->width > 0 && img->height > 0) {
                        char vb[96];
                        std::snprintf(vb, sizeof vb, "0 0 %d %d", img->width, img->height);
                        gfx::Matrix m = viewportMatrix(p.w, p.h, vb, attrOf(fe, "preserveAspectRatio"));
                        const gfx::Rect dst = m.map(gfx::Rect{0, 0, static_cast<float>(img->width), static_cast<float>(img->height)})
                                            .offset(p.x, p.y);
                        packRgbaToFloats(img->rgba.data(), img->width, img->height, p, data,
                                         dst.left, dst.top, dst.width(), dst.height());
                    }
                }
            }
        } else {
            p.kind = Kind::Passthrough;
        }

        const std::string& result = attrOf(fe, "result");
        prims.push_back(p);
        if (!result.empty()) results[result] = static_cast<int16_t>(prims.size() - 1);
    }
    return true;
}

namespace {

// The parts of a `filter` value: each function with its arguments, whatever
// parentheses and quotes are in them.
std::vector<std::string> filterParts(const std::string& v) {
    std::vector<std::string> out;
    size_t start = std::string::npos;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        const char c = v[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
            continue;
        }
        if (start == std::string::npos) {
            if (std::isspace(static_cast<unsigned char>(c))) continue;
            start = i;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '(') ++depth;
        else if (c == ')' && --depth <= 0) {
            out.push_back(v.substr(start, i + 1 - start));
            start = std::string::npos;
            depth = 0;
        }
    }
    return out;
}

}  // namespace

int pushFilterLayers(const SvgPaintCtx& ctx, const std::string& filter, const gfx::Rect& box, const gfx::Rect& painted,
                     const bromath::Color& currentColor, const CssLengthContext& lengths) {
    struct Step {
        std::vector<render::CssFilterParams> functions;   // or
        std::vector<SvgFilterPrimitive> prims;
        std::vector<float> data;
        gfx::Rect area;
        bool graph = false;
    };
    std::vector<Step> steps;
    gfx::Rect covered = painted;   // by what goes into the next step
    std::string run;
    auto endRun = [&] {
        if (run.empty()) return;
        Step s;
        s.functions = parseCSSFilter(run, currentColor, lengths);
        s.area = covered;
        run.clear();
        if (!s.functions.empty()) steps.push_back(std::move(s));
    };
    for (const std::string& part : filterParts(filter)) {
        if (lower(std::string_view(part).substr(0, 4)) != "url(") {
            run += part;
            run += ' ';
            continue;
        }
        Step s;
        s.graph = true;
        if (!buildReferenced(ctx, urlRef("url(" + part.substr(4)), box, s.prims, s.data, s.area)) continue;
        endRun();
        covered = s.area;
        steps.push_back(std::move(s));
    }
    endRun();

    for (auto s = steps.rbegin(); s != steps.rend(); ++s) {
        const gfx::Rect& a = s->area;
        if (!s->graph) ctx.r->saveLayerWithFilter(s->functions, a.left, a.top, a.width(), a.height());
        else if (a.empty()) ctx.r->saveLayerAlpha(0);   // no region: nothing is left
        else ctx.r->saveLayerWithSvgFilter(s->prims, s->data, a.left, a.top, a.width(), a.height());
    }
    return static_cast<int>(steps.size());
}

int pushFilterLayers(render::Renderer* r, const dom::Element* el, const std::string& filter, const gfx::Rect& box,
                     const bromath::Color& currentColor, const CssLengthContext& lengths,
                     const SvgImageResolver& images) {
    SvgPaintCtx ctx;
    ctx.r = r;
    ctx.root = el;
    ctx.images = &images;
    ctx.vpW = lengths.viewportW;
    ctx.vpH = lengths.viewportH;
    // (functions reach past the box, as what overflows it does)
    constexpr float kSpill = 50.0f;
    r->save();
    r->translate(box.left, box.top);
    const gfx::Rect own = gfx::Rect::xywh(0, 0, box.width(), box.height());
    const int layers = pushFilterLayers(ctx, filter, own, own.outset(kSpill, kSpill), currentColor, lengths);
    if (layers == 0) {
        r->restore();
        return 0;
    }
    r->translate(-box.left, -box.top);
    return layers + 1;
}

gfx::FilterRef svgFilterById(const dom::Element* from, const std::string& id, float width, float height,
                             gfx::FilterRef source) {
    if (!from) return source;
    SvgPaintCtx ctx;
    ctx.root = from;
    ctx.vpW = width;
    ctx.vpH = height;
    std::vector<SvgFilterPrimitive> prims;
    std::vector<float> data;
    gfx::Rect region;
    if (!buildReferenced(ctx, id, gfx::Rect::xywh(0, 0, width, height), prims, data, region)) return source;
    return render::svgFilter(prims, data, region, std::move(source));
}

} // namespace bro::layout
