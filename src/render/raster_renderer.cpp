#include "render/raster_renderer.h"
#include "render/filter_chain.h"
#include "render/font_family.h"
#include "render/font_generation.h"
#include "render/shared_pixels_image.h"
#include "render/system_font_mgr.h"

#include <include/core/SkBitmap.h>
#include <include/core/SkM44.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkFont.h>
#include <include/core/SkFontMetrics.h>
#include <include/core/SkFontMgr.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageFilter.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkRect.h>
#include <include/core/SkRRect.h>
#include <include/core/SkSurface.h>
#include <include/codec/SkCodec.h>
#include <include/effects/SkGradient.h>
#include <include/effects/SkDashPathEffect.h>
#include <include/core/SkMaskFilter.h>
#include <include/core/SkBlurTypes.h>
#include "broimage/encode.h"
#include "render/pixel_convert.h"
#ifdef _WIN32
#include <include/ports/SkTypeface_win.h>
#elif defined(__APPLE__)
#include <include/ports/SkFontMgr_mac_ct.h>
#else
#include <include/ports/SkFontMgr_fontconfig.h>
#include <include/ports/SkFontScanner_FreeType.h>
#endif
#include <include/utils/SkParsePath.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>

namespace bro::render {

using bromath::Color;

// CSS gradient interpolation: premultiplied sRGB so opaque-color → transparent
// fades through the color's hue (browser default), not through gray. See
// skia_backend.cpp for details.
static const SkGradient::Interpolation kCSSGradInterp = {
    SkGradient::Interpolation::InPremul::kYes,
    SkGradient::Interpolation::ColorSpace::kDestination,
    SkGradient::Interpolation::HueMethod::kShorter,
};

// Helper: build SkGradient::Colors from our ColorStop span
static SkGradient::Colors buildGradColors(std::span<const ColorStop> stops) {
    thread_local std::vector<SkColor4f> colors;
    thread_local std::vector<float> pos;
    colors.resize(stops.size());
    pos.resize(stops.size());
    for (size_t i = 0; i < stops.size(); i++) {
        // Colors are linear-float; Skia gradient expects sRGB-float (kDestination
        // = sRGB surface). Encode each channel back to sRGB at the boundary.
        const auto& c = stops[i].color;
        colors[i] = SkColor4f{bromath::clinearToSrgb(c.r),
                              bromath::clinearToSrgb(c.g),
                              bromath::clinearToSrgb(c.b),
                              c.a};
        pos[i] = stops[i].offset;
    }
    return SkGradient::Colors(SkSpan(colors), SkSpan(pos), SkTileMode::kClamp);
}

SkColor RasterRenderer::toSkColor(Color c) {
    bromath::Color8 p = bromath::ctoColor8(c);
    return SkColorSetARGB(p.a, p.r, p.g, p.b);
}

void RasterRenderer::clear(Color c) {
    if (canvas_) canvas_->clear(toSkColor(c));
}

void RasterRenderer::drawRect(float x, float y, float w, float h, Color c) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(c));
    paint.setStyle(SkPaint::kStroke_Style);
    canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
}

void RasterRenderer::drawRoundRect(float x, float y, float w, float h, float rx, float ry, Color c) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(c));
    paint.setStyle(SkPaint::kStroke_Style);
    canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h), rx, ry), paint);
}

void RasterRenderer::fillRect(float x, float y, float w, float h, Color c) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(c));
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
}

void RasterRenderer::fillRoundRect(float x, float y, float w, float h, float rx, float ry, Color c) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(c));
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h), rx, ry), paint);
}

static SkRRect makeRRectRaster(float x, float y, float w, float h, const Radii& r) {
    SkVector radii[4] = {
        {r.x[0], r.y[0]}, {r.x[1], r.y[1]},
        {r.x[2], r.y[2]}, {r.x[3], r.y[3]}
    };
    SkRRect rr;
    rr.setRectRadii(SkRect::MakeXYWH(x, y, w, h), radii);
    return rr;
}

void RasterRenderer::fillRoundRectRadii(float x, float y, float w, float h,
                                        const Radii& r, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kFill_Style);
    paint.setAntiAlias(true);
    canvas_->drawRRect(makeRRectRaster(x, y, w, h, r), paint);
}

void RasterRenderer::drawRoundRectRadii(float x, float y, float w, float h,
                                        const Radii& r, float strokeWidth, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(strokeWidth);
    paint.setAntiAlias(true);
    canvas_->drawRRect(makeRRectRaster(x, y, w, h, r), paint);
}

void RasterRenderer::setClipRRect(float x, float y, float w, float h, const Radii& r) {
    if (!canvas_) return;
    canvas_->clipRRect(makeRRectRaster(x, y, w, h, r), true);
}

void RasterRenderer::drawBoxShadowRadii(float x, float y, float w, float h,
                                        const Radii& r,
                                        float offsetX, float offsetY,
                                        float blur, float spread,
                                        Color color, bool inset) {
    if (!canvas_) return;
    if (r.isZero()) {
        drawBoxShadow(x, y, w, h, 0, 0, offsetX, offsetY, blur, spread, color, inset);
        return;
    }
    if (inset) {
        canvas_->save();
        canvas_->clipRRect(makeRRectRaster(x, y, w, h, r), true);

        float ix = x + offsetX + spread;
        float iy = y + offsetY + spread;
        float iw = w - spread * 2;
        float ih = h - spread * 2;
        Radii ir = r;
        for (int i = 0; i < 4; ++i) {
            ir.x[i] = std::max(0.0f, r.x[i] - spread);
            ir.y[i] = std::max(0.0f, r.y[i] - spread);
        }

        float pad = blur * 2 + 100;
        SkRect outerRect = SkRect::MakeXYWH(x - pad, y - pad, w + pad * 2, h + pad * 2);

        SkPathBuilder pb;
        pb.addRect(outerRect);
        pb.addRRect(makeRRectRaster(ix, iy, iw, ih, ir));
        pb.setFillType(SkPathFillType::kEvenOdd);
        SkPath path = pb.detach();

        SkPaint paint;
        paint.setAntiAlias(true);
        paint.setColor(toSkColor(color));
        if (blur > 0)
            paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
        canvas_->drawPath(path, paint);
        canvas_->restore();
        return;
    }
    float sx = x + offsetX - spread;
    float sy = y + offsetY - spread;
    float sw = w + spread * 2;
    float sh = h + spread * 2;
    Radii sr = r;
    for (int i = 0; i < 4; ++i) {
        sr.x[i] = std::max(0.0f, r.x[i] + spread);
        sr.y[i] = std::max(0.0f, r.y[i] + spread);
    }
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(toSkColor(color));
    if (blur > 0)
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    // Knock the border box out (see SkiaRenderer::drawBoxShadow).
    canvas_->save();
    canvas_->clipRRect(makeRRectRaster(x, y, w, h, r), SkClipOp::kDifference, true);
    canvas_->drawRRect(makeRRectRaster(sx, sy, sw, sh, sr), paint);
    canvas_->restore();
}

const ShapedRun* RasterRenderer::shapeText(std::string_view text, FontRef font,
                                   bool disableLigatures, TextDirection direction) {
    const FontEntry* fe = getOrCreateFont(font);
    if (!fe) return nullptr;
    return shaper_.shape(text, *fe->font, font.family, fe->style,
                         ensureFontMgr(), fallbackCache_,
                         direction, TextShapingEngine::ligaturesFor(disableLigatures, font.ligatures),
                         font.features);
}

void RasterRenderer::drawText(std::string_view text, float x, float y, FontRef font, Color c,
                              TextDirection direction) {
    drawTextEx(text, x, y, font, c, 0.0f, 0.0f, 0.0f, direction);
}

void RasterRenderer::drawTextEx(std::string_view text, float x, float y,
                                FontRef font, Color c,
                                float letterSpacing, float blur,
                                float wordSpacing, TextDirection direction) {
    if (!canvas_ || text.empty()) return;
    const ShapedRun* run = shapeText(text, font, letterSpacing != 0.0f, direction);
    if (!run) return;
    sk_sp<SkTextBlob> blob = run->makeBlob(Spacing{letterSpacing, wordSpacing});
    if (!blob) return;

    SkPaint paint;
    paint.setColor(toSkColor(c));
    if (blur > 0) {
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    }
    canvas_->drawTextBlob(blob, x, y, paint);
}

bool RasterRenderer::drawTextBlob(const SkTextBlob* blob, float x, float y,
                                  Color c, float blur) {
    if (!canvas_ || !blob) return true;
    SkPaint paint;
    paint.setColor(toSkColor(c));
    if (blur > 0) {
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    }
    canvas_->drawTextBlob(blob, x, y, paint);
    return true;
}

TextMetrics RasterRenderer::measureText(std::string_view text, FontRef font,
                                        TextDirection direction) {
    const FontEntry* fePtr = getOrCreateFont(font);
    if (!fePtr) return {};
    SkFontMetrics fm;
    fePtr->font->getMetrics(&fm);
    if (text.empty()) return { 0.0f, 0.0f, -fm.fAscent, fm.fDescent, fm.fLeading, fm.fXHeight };
    const ShapedRun* run = shapeText(text, font, false, direction);
    if (!run) return { 0.0f, 0.0f, -fm.fAscent, fm.fDescent, fm.fLeading, fm.fXHeight };
    return { run->width(), run->bounds().height(),
             -fm.fAscent, fm.fDescent, fm.fLeading, fm.fXHeight };
}

SkFontMgr* RasterRenderer::ensureFontMgr() {
    if (fontMgr_) return fontMgr_.get();
    fontMgr_ = sk_ref_sp(systemFontMgr());
    return fontMgr_.get();
}

bool RasterRenderer::registerCustomFont(const std::string& family, const FontBytes& bytes,
                                        int weight, bool italic) {
    auto typeface = makeTypefaceFromBytes(bytes.keep, bytes.data, bytes.size);
    if (!typeface) return false;
    customFonts_.push_back({family, weight, italic, typeface});
    // Runs hold SkFonts derived from fonts_, so they go first.
    shaper_.clear();
    fonts_.clear();
    fallbackCache_.clear();
    noteFontRegistered();
    return true;
}

const RasterRenderer::FontEntry* RasterRenderer::getOrCreateFont(FontRef ref) {
    FontKey key{std::string(ref.family), ref.size, ref.weight, ref.italic, ref.geometric};
    auto it = fonts_.find(key);
    if (it != fonts_.end()) return &it->second;
    if (fonts_.size() >= 1024) {
        shaper_.clear();
        fonts_.clear();
    }

    SkFontStyle style(ref.weight, SkFontStyle::kNormal_Width,
                      ref.italic ? SkFontStyle::kItalic_Slant : SkFontStyle::kUpright_Slant);
    SkFontMgr* mgrRaw = ensureFontMgr();

    CustomFontMatch custom;
    sk_sp<SkTypeface> typeface = bro::render::resolveFontFamilyList(
        ref.family, style, mgrRaw, customFonts_, &custom);
    auto sk_font = std::make_unique<SkFont>(typeface, ref.size);
    sk_font->setEdging(SkFont::Edging::kAntiAlias);
    // Subpixel advances. HarfBuzz asks the SkFont for glyph widths and rounds
    // each one to a whole pixel unless the font says it wants subpixel
    // positioning (SkShaper_harfbuzz.cpp's skhb_glyph_h_advance), which
    // quantizes every advance and drifts a run's width away from what the
    // font actually specifies. Browsers position text subpixel; so do we.
    sk_font->setSubpixel(true);
    if (ref.geometric) applyGeometricOutlines(*sk_font);
    applyFontSynthesis(*sk_font, custom);
    auto [ins, _] = fonts_.emplace(std::move(key),
        FontEntry{ std::move(typeface), std::move(sk_font), style });
    return &ins->second;
}

void RasterRenderer::drawLine(float x1, float y1, float x2, float y2, Color c, float thickness) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(c));
    paint.setStrokeWidth(thickness);
    paint.setStyle(SkPaint::kStroke_Style);
    canvas_->drawLine(x1, y1, x2, y2, paint);
}

void RasterRenderer::drawImage(const void* data, size_t len, float x, float y, float w, float h,
                               uint64_t imageId) {
    if (!canvas_) return;
    // Decoding happens once per image id; subsequent frames reuse the SkImage.
    sk_sp<SkImage> image = imageCache_.resolve(imageId, data, len);
    if (!image) return;
    canvas_->drawImageRect(image, SkRect::MakeXYWH(x, y, w, h),
                           imageSamplingOptions(ImageSampling::Smooth, /*mipmaps=*/true));
}

void RasterRenderer::drawPixelsRGBA(const uint8_t* rgba, int srcW, int srcH, int stride,
                                    float x, float y, float w, float h) {
    if (!canvas_ || !rgba || srcW <= 0 || srcH <= 0) return;
    size_t rowBytes = static_cast<size_t>(stride);
    if (stride <= 0) {
        if (static_cast<size_t>(srcW) > SIZE_MAX / 4) return;
        rowBytes = static_cast<size_t>(srcW) * 4;
    }

    SkImageInfo info = SkImageInfo::Make(srcW, srcH, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    SkBitmap bmp;
    if (!bmp.installPixels(info, const_cast<uint8_t*>(rgba), rowBytes)) return;
    auto image = bmp.asImage();
    if (!image) return;
    canvas_->drawImageRect(image, SkRect::MakeXYWH(x, y, w, h),
                           imageSamplingOptions(ImageSampling::Smooth, /*mipmaps=*/false));
}

void RasterRenderer::drawSharedPixels(const SharedPixels& px, float sx, float sy, float sw, float sh,
                                      float x, float y, float w, float h, ImageSampling sampling) {
    // No cache: the image wraps the pixels without copying them.
    if (canvas_)
        drawSharedPixelsImage(canvas_, makeSharedPixelsImage(px), sx, sy, sw, sh, x, y, w, h, sampling,
                              /*mipmaps=*/true);
}

void RasterRenderer::saveLayerMask(MaskMode mode) {
    if (!canvas_) return;
    SkPaint paint;
    SetMaskLayerPaint(mode, paint);
    canvas_->saveLayer(nullptr, &paint);
}

void RasterRenderer::saveLayerWithSvgFilter(std::span<const SvgFilterPrimitive> prims,
                                            std::span<const float> data,
                                            float x, float y, float w, float h) {
    if (!canvas_) return;
    const SkRect region = SkRect::MakeXYWH(x, y, w, h);
    SkPaint paint;
    paint.setImageFilter(BuildSvgFilterGraph(prims, data, region));
    canvas_->saveLayer(SkCanvas::SaveLayerRec(&region, &paint));
}

void RasterRenderer::drawCircle(float cx, float cy, float r,
                                Color fill, Color stroke, float strokeWidth) {
    if (!canvas_) return;
    if (fill.a > 0) {
        SkPaint paint; paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style); paint.setAntiAlias(true);
        canvas_->drawCircle(cx, cy, r, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint; paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style); paint.setStrokeWidth(strokeWidth); paint.setAntiAlias(true);
        canvas_->drawCircle(cx, cy, r, paint);
    }
}

void RasterRenderer::drawEllipse(float cx, float cy, float rx, float ry,
                                  Color fill, Color stroke, float strokeWidth) {
    if (!canvas_) return;
    SkRect oval = SkRect::MakeXYWH(cx - rx, cy - ry, rx * 2, ry * 2);
    if (fill.a > 0) {
        SkPaint paint; paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style); paint.setAntiAlias(true);
        canvas_->drawOval(oval, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint; paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style); paint.setStrokeWidth(strokeWidth); paint.setAntiAlias(true);
        canvas_->drawOval(oval, paint);
    }
}

void RasterRenderer::drawPath(std::string_view svgPathData,
                               Color fill, Color stroke, float strokeWidth) {
    if (!canvas_ || svgPathData.empty()) return;
    auto pathOpt = SkParsePath::FromSVGString(std::string(svgPathData).c_str());
    if (!pathOpt) return;
    const SkPath& path = *pathOpt;
    if (fill.a > 0) {
        SkPaint paint; paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style); paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint; paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style); paint.setStrokeWidth(strokeWidth); paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
}

void RasterRenderer::drawPolygon(std::span<const PointF> points,
                                  Color fill, Color stroke, float strokeWidth) {
    if (!canvas_ || points.size() < 2) return;
    SkPathBuilder builder;
    builder.moveTo(points[0].x, points[0].y);
    for (size_t i = 1; i < points.size(); i++) builder.lineTo(points[i].x, points[i].y);
    builder.close();
    SkPath path = builder.detach();
    if (fill.a > 0) {
        SkPaint paint; paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style); paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint; paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style); paint.setStrokeWidth(strokeWidth); paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
}

void RasterRenderer::drawPolyline(std::span<const PointF> points,
                                   Color stroke, float strokeWidth) {
    if (!canvas_ || points.size() < 2) return;
    SkPathBuilder builder;
    builder.moveTo(points[0].x, points[0].y);
    for (size_t i = 1; i < points.size(); i++) builder.lineTo(points[i].x, points[i].y);
    SkPath path = builder.detach();
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint; paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style); paint.setStrokeWidth(strokeWidth); paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
}

void RasterRenderer::drawBoxShadow(float x, float y, float w, float h,
                                   float rx, float ry,
                                   float offsetX, float offsetY,
                                   float blur, float spread,
                                   Color color, bool inset) {
    if (!canvas_) return;

    if (inset) {
        canvas_->save();
        SkRect clipRect = SkRect::MakeXYWH(x, y, w, h);
        if (rx > 0 || ry > 0)
            canvas_->clipRRect(SkRRect::MakeRectXY(clipRect, rx, ry));
        else
            canvas_->clipRect(clipRect);
        float ix = x + offsetX + spread;
        float iy = y + offsetY + spread;
        float iw = w - spread * 2;
        float ih = h - spread * 2;
        float ir = std::max(0.0f, rx - spread);
        float pad = blur * 2 + 100;
        SkRect outerRect = SkRect::MakeXYWH(x - pad, y - pad, w + pad * 2, h + pad * 2);
        SkPathBuilder pb;
        pb.addRect(outerRect);
        if (ir > 0)
            pb.addRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(ix, iy, iw, ih), ir, ir));
        else
            pb.addRect(SkRect::MakeXYWH(ix, iy, iw, ih));
        pb.setFillType(SkPathFillType::kEvenOdd);
        SkPath path = pb.detach();
        SkPaint paint;
        paint.setAntiAlias(true);
        paint.setColor(toSkColor(color));
        if (blur > 0)
            paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
        canvas_->drawPath(path, paint);
        canvas_->restore();
        return;
    }

    float sx2 = x + offsetX - spread;
    float sy2 = y + offsetY - spread;
    float sw = w + spread * 2;
    float sh = h + spread * 2;
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(toSkColor(color));
    if (blur > 0)
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    // Knock the border box out so the outer shadow stays outside the element
    // (see SkiaRenderer::drawBoxShadow).
    canvas_->save();
    SkRect borderBox = SkRect::MakeXYWH(x, y, w, h);
    if (rx > 0 || ry > 0)
        canvas_->clipRRect(SkRRect::MakeRectXY(borderBox, rx, ry), SkClipOp::kDifference, true);
    else
        canvas_->clipRect(borderBox, SkClipOp::kDifference, true);
    if (rx > 0 || ry > 0)
        canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(sx2, sy2, sw, sh), rx, ry), paint);
    else
        canvas_->drawRect(SkRect::MakeXYWH(sx2, sy2, sw, sh), paint);
    canvas_->restore();
}

void RasterRenderer::save() { if (canvas_) canvas_->save(); }
void RasterRenderer::restore() { if (canvas_) canvas_->restore(); }
void RasterRenderer::saveLayerAlpha(uint8_t alpha) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setAlphaf(alpha / 255.0f);
    canvas_->saveLayer(nullptr, &paint);
}
void RasterRenderer::translate(float dx, float dy) { if (canvas_) canvas_->translate(dx, dy); }
void RasterRenderer::scale(float sx, float sy) { if (canvas_) canvas_->scale(sx, sy); }
void RasterRenderer::rotate(float degrees) { if (canvas_) canvas_->rotate(degrees); }
void RasterRenderer::saveLayerWithFilter(std::span<const CssFilterParams> filters,
                                         float x, float y, float w, float h) {
    if (!canvas_) return;
    SkPaint paint;
    auto imgFilter = BuildSkImageFilterChain(filters);
    paint.setImageFilter(imgFilter);
    // Expand bounds to the filter's output extent (drop-shadow offset, blur
    // spread) so those pixels aren't clipped. See SkiaRenderer for details.
    SkRect bounds = SkRect::MakeXYWH(x, y, w, h);
    if (imgFilter) bounds = imgFilter->computeFastBounds(bounds);
    canvas_->saveLayer(SkCanvas::SaveLayerRec(&bounds, &paint));
}
void RasterRenderer::drawBackdropFilter(std::span<const CssFilterParams> filters,
                                        float x, float y, float w, float h, const Radii& r,
                                        float opacity) {
    if (!canvas_) return;
    DrawSkBackdropFilter(canvas_, filters, makeRRectRaster(x, y, w, h, r), opacity);
}
void RasterRenderer::saveLayerWithBlend(BlendMode mode) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setBlendMode(toSkBlendMode(mode));
    canvas_->saveLayer(nullptr, &paint);
}
void RasterRenderer::concat(float a, float b, float c, float d, float e, float f) {
    if (!canvas_) return;
    SkMatrix m = SkMatrix::MakeAll(a, c, e, b, d, f, 0, 0, 1);
    canvas_->concat(m);
}

void RasterRenderer::concat4x4(const float m[16]) {
    if (!canvas_) return;
    // Input is column-major (m[0..3] = col 0, ...). SkM44 takes 16 scalars in
    // ROW-major order via its 16-arg constructor.
    SkM44 mat(m[0], m[4], m[ 8], m[12],
              m[1], m[5], m[ 9], m[13],
              m[2], m[6], m[10], m[14],
              m[3], m[7], m[11], m[15]);
    canvas_->concat(mat);
}

void RasterRenderer::setClip(float x, float y, float w, float h) {
    if (canvas_) canvas_->clipRect(SkRect::MakeXYWH(x, y, w, h));
}

void RasterRenderer::resetClip() {
    if (!canvas_) return;
    canvas_->restore();
    canvas_->save();
}

void RasterRenderer::setClipPolygon(std::span<const render::PointF> points) {
    if (!canvas_ || points.empty()) return;
    SkPathBuilder pb;
    pb.moveTo(points[0].x, points[0].y);
    for (size_t i = 1; i < points.size(); ++i) {
        pb.lineTo(points[i].x, points[i].y);
    }
    pb.close();
    canvas_->clipPath(pb.detach(), SkClipOp::kIntersect, /*doAntiAlias=*/true);
}

void RasterRenderer::fillLinearGradient(float x, float y, float w, float h,
                                         float startX, float startY, float endX, float endY,
                                         std::span<const ColorStop> stops) {
    if (!canvas_ || stops.empty()) return;
    SkPoint pts[2] = { {startX, startY}, {endX, endY} };
    auto shader = SkShaders::LinearGradient(pts, SkGradient(buildGradColors(stops), kCSSGradInterp));
    SkPaint paint;
    paint.setShader(shader);
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->save();
    canvas_->clipRect(SkRect::MakeXYWH(x, y, w, h));
    canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    canvas_->restore();
}

void RasterRenderer::fillRadialGradient(float x, float y, float w, float h,
                                         float cx, float cy, float rx, float ry,
                                         std::span<const ColorStop> stops) {
    if (!canvas_ || stops.empty()) return;
    float r = std::max(rx, ry);
    if (r < 0.001f) r = 0.001f;
    SkPaint paint;
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->save();
    canvas_->clipRect(SkRect::MakeXYWH(x, y, w, h));
    if (std::abs(rx - ry) > 0.001f && rx > 0 && ry > 0) {
        // Ellipse gradient: scale the canvas vertically around the center so a
        // circle of radius rx draws as an ellipse with vertical radius ry. The
        // drawRect runs AFTER the scale, so its Y range must be expanded by
        // the inverse scale factor to still cover the entire (clipped) box.
        // Without this, the rect ends up vertically shrunk and corners are
        // not filled by the gradient.
        canvas_->translate(cx, cy);
        canvas_->scale(1.0f, ry / rx);
        canvas_->translate(-cx, -cy);
        paint.setShader(SkShaders::RadialGradient({cx, cy}, rx,
            SkGradient(buildGradColors(stops), kCSSGradInterp)));
        float invS = rx / ry;
        float pyTop    = cy + (y - cy) * invS;
        float pyBottom = cy + ((y + h) - cy) * invS;
        canvas_->drawRect(SkRect::MakeLTRB(x, pyTop, x + w, pyBottom), paint);
    } else {
        paint.setShader(SkShaders::RadialGradient({cx, cy}, r,
            SkGradient(buildGradColors(stops), kCSSGradInterp)));
        canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    }
    canvas_->restore();
}

void RasterRenderer::fillConicGradient(float x, float y, float w, float h,
                                        float cx, float cy, float angleDeg,
                                        std::span<const ColorStop> stops) {
    if (!canvas_ || stops.empty()) return;
    // See SkiaRenderer::fillConicGradient: full [0,360] sweep + a -90° (plus
    // CSS "from" angle) local-matrix rotation so the 270..360 arc isn't clamped.
    SkMatrix lm = SkMatrix::RotateDeg(angleDeg - 90.0f, {cx, cy});
    auto shader = SkShaders::SweepGradient({cx, cy}, 0.0f, 360.0f,
        SkGradient(buildGradColors(stops), kCSSGradInterp), &lm);
    SkPaint paint;
    paint.setShader(shader);
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->save();
    canvas_->clipRect(SkRect::MakeXYWH(x, y, w, h));
    canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    canvas_->restore();
}

// SVG paint-server helpers — mirror skia_backend.cpp (this TU has its own
// buildGradColors/kCSSGradInterp statics).
static SkGradient::Colors buildGradColorsTiled(std::span<const ColorStop> stops, SkTileMode tm) {
    thread_local std::vector<SkColor4f> colors;
    thread_local std::vector<float> pos;
    colors.resize(stops.size());
    pos.resize(stops.size());
    for (size_t i = 0; i < stops.size(); i++) {
        const auto& c = stops[i].color;
        colors[i] = SkColor4f{bromath::clinearToSrgb(c.r), bromath::clinearToSrgb(c.g),
                              bromath::clinearToSrgb(c.b), c.a};
        pos[i] = stops[i].offset;
    }
    return SkGradient::Colors(SkSpan(colors), SkSpan(pos), tm);
}

static SkTileMode toTileModeR(GradientPaint::Spread s) {
    switch (s) {
        case GradientPaint::Spread::Reflect: return SkTileMode::kMirror;
        case GradientPaint::Spread::Repeat:  return SkTileMode::kRepeat;
        default:                             return SkTileMode::kClamp;
    }
}

static sk_sp<SkShader> makeSvgShader(const GradientPaint& gp, std::span<const ColorStop> stops) {
    if (stops.empty()) return nullptr;
    SkMatrix lm = SkMatrix::MakeAll(gp.transform[0], gp.transform[2], gp.transform[4],
                                    gp.transform[1], gp.transform[3], gp.transform[5],
                                    0, 0, 1);
    SkTileMode tm = toTileModeR(gp.spread);
    if (gp.kind == GradientPaint::Kind::Linear) {
        SkPoint pts[2] = {{gp.p0[0], gp.p0[1]}, {gp.p1[0], gp.p1[1]}};
        return SkShaders::LinearGradient(pts,
            SkGradient(buildGradColorsTiled(stops, tm), kCSSGradInterp), &lm);
    }
    if (gp.kind == GradientPaint::Kind::Radial) {
        float r = gp.radius > 0.0001f ? gp.radius : 0.0001f;
        SkPoint center{gp.center[0], gp.center[1]};
        if (gp.hasFocal) {
            SkPoint focal{gp.focal[0], gp.focal[1]};
            return SkShaders::TwoPointConicalGradient(focal, 0.0f, center, r,
                SkGradient(buildGradColorsTiled(stops, tm), kCSSGradInterp), &lm);
        }
        return SkShaders::RadialGradient(center, r,
            SkGradient(buildGradColorsTiled(stops, tm), kCSSGradInterp), &lm);
    }
    return nullptr;
}

// The fill pass, then the stroke pass, of an SVG shape or text: `draw` draws
// the geometry with each paint.
template <typename Draw>
static void paintSvgPasses(const GradientPaint& fill, std::span<const ColorStop> fillStops,
                           const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                           const StrokeStyle& ss, std::span<const float> dash,
                           SkColor fillColor, SkColor strokeColor, Draw&& draw) {
    if (fill.kind != GradientPaint::Kind::None) {
        SkPaint paint;
        paint.setStyle(SkPaint::kFill_Style);
        paint.setAntiAlias(true);
        if (fill.kind == GradientPaint::Kind::Solid) {
            if (fill.color.a > 0) { paint.setColor(fillColor); draw(paint); }
        } else if (auto sh = makeSvgShader(fill, fillStops)) {
            paint.setShader(sh); draw(paint);
        }
    }
    if (stroke.kind != GradientPaint::Kind::None && ss.width > 0) {
        SkPaint paint;
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setAntiAlias(true);
        paint.setStrokeWidth(ss.width);
        paint.setStrokeCap(ss.cap == StrokeStyle::Cap::Round  ? SkPaint::kRound_Cap
                         : ss.cap == StrokeStyle::Cap::Square ? SkPaint::kSquare_Cap
                                                              : SkPaint::kButt_Cap);
        paint.setStrokeJoin(ss.join == StrokeStyle::Join::Round ? SkPaint::kRound_Join
                          : ss.join == StrokeStyle::Join::Bevel ? SkPaint::kBevel_Join
                                                                : SkPaint::kMiter_Join);
        paint.setStrokeMiter(ss.miterLimit);
        if (dash.size() >= 2) {
            paint.setPathEffect(SkDashPathEffect::Make(SkSpan(dash.data(), dash.size()), ss.dashOffset));
        }
        if (stroke.kind == GradientPaint::Kind::Solid) {
            if (stroke.color.a > 0) { paint.setColor(strokeColor); draw(paint); }
        } else if (auto sh = makeSvgShader(stroke, strokeStops)) {
            paint.setShader(sh); draw(paint);
        }
    }
}

void RasterRenderer::drawSvgPath(std::string_view d, PathFillRule rule,
                                 const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                 const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                 const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas_ || d.empty()) return;
    auto pathOpt = SkParsePath::FromSVGString(std::string(d).c_str());
    if (!pathOpt) return;
    SkPath path = *pathOpt;
    path.setFillType(rule == PathFillRule::EvenOdd ? SkPathFillType::kEvenOdd
                                                   : SkPathFillType::kWinding);
    paintSvgPasses(fill, fillStops, stroke, strokeStops, ss, dash, toSkColor(fill.color),
                   toSkColor(stroke.color), [&](const SkPaint& p) { canvas_->drawPath(path, p); });
}

void RasterRenderer::drawSvgText(std::string_view text, float x, float y, FontRef font,
                                 TextDirection direction,
                                 const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                 const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                 const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas_ || text.empty()) return;
    const ShapedRun* run = shapeText(text, font, false, direction);
    if (!run) return;
    sk_sp<SkTextBlob> blob = run->makeBlob(Spacing{});
    drawSvgTextBlob(blob.get(), x, y, fill, fillStops, stroke, strokeStops, ss, dash);
}

void RasterRenderer::drawSvgTextBlob(const SkTextBlob* blob, float x, float y,
                                     const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                     const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                     const StrokeStyle& ss, std::span<const float> dash) {
    if (!canvas_ || !blob) return;
    paintSvgPasses(fill, fillStops, stroke, strokeStops, ss, dash, toSkColor(fill.color),
                   toSkColor(stroke.color), [&](const SkPaint& p) { canvas_->drawTextBlob(blob, x, y, p); });
}

void RasterRenderer::clipSvgPath(std::string_view d, PathFillRule rule) {
    if (!canvas_ || d.empty()) return;
    auto pathOpt = SkParsePath::FromSVGString(std::string(d).c_str());
    if (!pathOpt) return;
    SkPath path = *pathOpt;
    path.setFillType(rule == PathFillRule::EvenOdd ? SkPathFillType::kEvenOdd
                                                   : SkPathFillType::kWinding);
    canvas_->clipPath(path, SkClipOp::kIntersect, /*doAntiAlias=*/true);
}

void RasterRenderer::beginFrame(int width, int height) {
    if (width <= 0 || height <= 0) {
        surface_.reset();
        canvas_ = nullptr;
        return;
    }
    if (!surface_ || surface_->width() != width || surface_->height() != height) {
        surface_ = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height));
    }
    canvas_ = surface_ ? surface_->getCanvas() : nullptr;
    if (canvas_) canvas_->save();

    imageCache_.beginFrame();
}

void RasterRenderer::endFrame() {
    if (canvas_) canvas_->restore();
    canvas_ = nullptr;
}

bool RasterRenderer::saveScreenshot(const std::string& path) {
    if (!surface_) return false;
    sk_sp<SkImage> image = surface_->makeImageSnapshot();
    if (!image) return false;
    SkPixmap pixmap;
    if (!image->peekPixels(&pixmap)) return false;

    const int w = pixmap.width(), h = pixmap.height();
    std::vector<uint8_t> rgba = pixmapToRgba(pixmap);
    if (rgba.empty()) return false;

    return broimage::encode_png_file(path, rgba.data(), w, h, 4);
}

std::vector<uint8_t> RasterRenderer::capturePixels() {
    if (!surface_) return {};
    sk_sp<SkImage> image = surface_->makeImageSnapshot();
    if (!image) return {};
    SkPixmap pixmap;
    if (!image->peekPixels(&pixmap)) return {};

    return pixmapToRgba(pixmap);
}

} // namespace bro::render
