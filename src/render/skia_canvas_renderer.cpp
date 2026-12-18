#include "render/skia_canvas_renderer.h"
#include "render/filter_chain.h"
#include "render/font_generation.h"
#include "render/shadow_ninepatch.h"
#include "render/shared_pixels_image.h"
#include "render/skia_paint_helpers.h"
#include "render/system_font_mgr.h"

#include <include/core/SkBitmap.h>
#include <include/core/SkBlurTypes.h>
#include <include/core/SkFontMetrics.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageFilter.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkM44.h>
#include <include/core/SkMaskFilter.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkRect.h>
#include <include/core/SkRRect.h>
#include <include/core/SkTextBlob.h>
#include <include/utils/SkParsePath.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::render {

using bromath::Color;

namespace {

// Build an SkRRect with per-corner radii. Order in Radii: TL, TR, BR, BL —
// matches SkRRect::Corner enum.
SkRRect makeRRect(float x, float y, float w, float h, const Radii& r) {
    SkVector radii[4] = {
        {r.x[0], r.y[0]}, {r.x[1], r.y[1]},
        {r.x[2], r.y[2]}, {r.x[3], r.y[3]}
    };
    SkRRect rr;
    rr.setRectRadii(SkRect::MakeXYWH(x, y, w, h), radii);
    return rr;
}

} // namespace

SkiaCanvasRenderer::~SkiaCanvasRenderer() {
    // Shaped runs hold SkFonts derived from fonts_ — drop them first.
    shaper_.clear();
    fonts_.clear();
    surface_.reset();
}

SkColor SkiaCanvasRenderer::toSkColor(Color c) {
    return colorToSkColor(c);
}

void SkiaCanvasRenderer::clear(Color color) {
    if (canvas_) canvas_->clear(toSkColor(color));
}

void SkiaCanvasRenderer::drawRect(float x, float y, float w, float h, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kStroke_Style);
    canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
}

void SkiaCanvasRenderer::drawRoundRect(float x, float y, float w, float h, float rx, float ry, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kStroke_Style);
    canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h), rx, ry), paint);
}

void SkiaCanvasRenderer::fillRect(float x, float y, float w, float h, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
}

void SkiaCanvasRenderer::fillRoundRect(float x, float y, float w, float h, float rx, float ry, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kFill_Style);
    canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h), rx, ry), paint);
}

void SkiaCanvasRenderer::fillRoundRectRadii(float x, float y, float w, float h,
                                            const Radii& r, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kFill_Style);
    paint.setAntiAlias(true);
    canvas_->drawRRect(makeRRect(x, y, w, h, r), paint);
}

void SkiaCanvasRenderer::drawRoundRectRadii(float x, float y, float w, float h,
                                            const Radii& r, float strokeWidth, Color color) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(strokeWidth);
    paint.setAntiAlias(true);
    canvas_->drawRRect(makeRRect(x, y, w, h, r), paint);
}

void SkiaCanvasRenderer::setClipRRect(float x, float y, float w, float h, const Radii& r) {
    if (!canvas_) return;
    canvas_->clipRRect(makeRRect(x, y, w, h, r), true /*antialias*/);
}

const ShapedRun* SkiaCanvasRenderer::shapeText(std::string_view text, FontRef font,
                                               bool disableLigatures, TextDirection direction) {
    const FontEntry* fe = getOrCreateFont(font);
    if (!fe) return nullptr;
    return shaper_.shape(text, *fe->font, font.family, fe->style,
                         ensureFontMgr(), fallbackCache_,
                         direction, TextShapingEngine::ligaturesFor(disableLigatures, font.ligatures),
                         font.features);
}

void SkiaCanvasRenderer::drawText(std::string_view text, float x, float y, FontRef font, Color color,
                                  TextDirection direction) {
    drawTextEx(text, x, y, font, color, 0.0f, 0.0f, 0.0f, direction);
}

void SkiaCanvasRenderer::drawTextEx(std::string_view text, float x, float y,
                                    FontRef font, Color color,
                                    float letterSpacing, float blur,
                                    float wordSpacing, TextDirection direction) {
    if (!canvas_ || text.empty()) return;
    const ShapedRun* run = shapeText(text, font, letterSpacing != 0.0f, direction);
    if (!run) return;
    sk_sp<SkTextBlob> blob = run->makeBlob(Spacing{letterSpacing, wordSpacing});
    if (!blob) return;

    SkPaint paint;
    paint.setColor(toSkColor(color));
    if (blur > 0) {
        // Skia sigma matches CSS blur radius / 2 (the same convention used
        // by drawBoxShadow). MakeBlur draws a Gaussian falloff over the
        // glyph mask, producing the text-shadow halo.
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    }
    canvas_->drawTextBlob(blob, x, y, paint);
}

bool SkiaCanvasRenderer::drawTextBlob(const SkTextBlob* blob, float x, float y,
                                      Color color, float blur) {
    if (!canvas_ || !blob) return true;  // nothing to draw, but handled
    SkPaint paint;
    paint.setColor(toSkColor(color));
    if (blur > 0) {
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    }
    canvas_->drawTextBlob(blob, x, y, paint);
    return true;
}

TextMetrics SkiaCanvasRenderer::measureText(std::string_view text, FontRef font,
                                            TextDirection direction) {
    const FontEntry* fePtr = getOrCreateFont(font);
    if (!fePtr) return {};
    SkFontMetrics fm;
    fePtr->font->getMetrics(&fm);
    if (text.empty()) {
        return { 0.0f, 0.0f, -fm.fAscent, fm.fDescent, fm.fLeading, fm.fXHeight };
    }
    const ShapedRun* run = shapeText(text, font, false, direction);
    if (!run) return { 0.0f, 0.0f, -fm.fAscent, fm.fDescent, fm.fLeading, fm.fXHeight };
    return { run->width(), run->bounds().height(),
             -fm.fAscent, fm.fDescent, fm.fLeading, fm.fXHeight };
}

SkFontMgr* SkiaCanvasRenderer::ensureFontMgr() {
    if (fontMgr_) return fontMgr_.get();
    fontMgr_ = sk_ref_sp(systemFontMgr());
    return fontMgr_.get();
}

const SkiaCanvasRenderer::FontEntry* SkiaCanvasRenderer::getOrCreateFont(FontRef ref) {
    FontKey key{std::string(ref.family), ref.size, ref.weight, ref.italic, ref.geometric};
    auto it = fonts_.find(key);
    if (it != fonts_.end()) return &it->second;
    if (fonts_.size() >= 1024) {
        shaper_.clear();
        fonts_.clear();
    }

    SkFontStyle style(ref.weight,
                      SkFontStyle::kNormal_Width,
                      ref.italic ? SkFontStyle::kItalic_Slant : SkFontStyle::kUpright_Slant);

    // Reuse the renderer-wide SkFontMgr so per-glyph fallback (matchFamily-
    // StyleCharacter in font_fallback.cpp) shares the same system manager.
    SkFontMgr* font_mgr = ensureFontMgr();

    // The one family resolution every renderer shares (font_family.cpp):
    // @font-face faces, generic names, the platform's matches and aliases.
    CustomFontMatch custom;
    sk_sp<SkTypeface> typeface = resolveFontFamilyList(ref.family, style, font_mgr, customFonts_, &custom);
    auto sk_font = std::make_unique<SkFont>(typeface, ref.size);
    sk_font->setEdging(SkFont::Edging::kAntiAlias);
    // Subpixel advances. HarfBuzz asks the SkFont for glyph widths and rounds
    // each one to a whole pixel unless the font says it wants subpixel
    // positioning (SkShaper_harfbuzz.cpp's skhb_glyph_h_advance), which
    // quantizes every advance and drifts a run's width away from what the
    // font actually specifies. Browsers position text subpixel; so do we.
    sk_font->setSubpixel(true);
#if !defined(_WIN32) && !defined(__APPLE__)
    // FreeType's default kNormal executes horizontal TrueType bytecode hinting,
    // snapping glyph advances to integers even with setSubpixel(true). System
    // fonts on Linux follow Fontconfig's slight-hinting default, while custom
    // @font-face web fonts keep Skia's default kNormal to match Blink/Chromium.
    if (!custom.face) {
        sk_font->setHinting(SkFontHinting::kSlight);
    }
#endif
    if (ref.geometric) applyGeometricOutlines(*sk_font);
    applyFontSynthesis(*sk_font, custom);

    auto [ins, _] = fonts_.emplace(std::move(key),
        FontEntry{std::move(typeface), std::move(sk_font), style});
    return &ins->second;
}

bool SkiaCanvasRenderer::registerCustomFont(const std::string& family, const FontBytes& bytes,
                                            int weight, bool italic) {
    auto typeface = makeTypefaceFromBytes(bytes.keep, bytes.data, bytes.size);
    if (!typeface) return false;
    customFonts_.push_back({family, weight, italic, typeface});
    // The same descriptor can now resolve to a different face, so every run
    // shaped against the old one is stale — and so is every cached SkFont
    // (runs hold SkFonts derived from fonts_, so they go first).
    shaper_.clear();
    fonts_.clear();
    fallbackCache_.clear();
    noteFontRegistered();
    return true;
}

void SkiaCanvasRenderer::drawLine(float x1, float y1, float x2, float y2, Color color, float thickness) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setColor(toSkColor(color));
    paint.setStrokeWidth(thickness);
    paint.setStyle(SkPaint::kStroke_Style);
    canvas_->drawLine(x1, y1, x2, y2, paint);
}

void SkiaCanvasRenderer::drawImage(const void* data, size_t len, float x, float y, float w, float h,
                                   uint64_t imageId) {
    if (!canvas_) return;
    sk_sp<SkImage> image = imageCache_.resolve(imageId, data, len);
    if (!image) return;
    canvas_->drawImageRect(image, SkRect::MakeXYWH(x, y, w, h),
                           imageSamplingOptions(ImageSampling::Smooth, /*mipmaps=*/true));
}

void SkiaCanvasRenderer::drawPixelsRGBA(const uint8_t* rgba, int srcW, int srcH, int stride,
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

void SkiaCanvasRenderer::drawSharedPixels(const SharedPixels& px, float sx, float sy, float sw, float sh,
                                          float x, float y, float w, float h, ImageSampling sampling) {
    if (canvas_)
        drawSharedPixelsImage(canvas_, makeSharedPixelsImage(px), sx, sy, sw, sh, x, y, w, h, sampling,
                              /*mipmaps=*/true);
}

void SkiaCanvasRenderer::drawBoxShadowRadii(float x, float y, float w, float h,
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
        canvas_->clipRRect(makeRRect(x, y, w, h, r), true);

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
        pb.addRRect(makeRRect(ix, iy, iw, ih, ir));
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
    // Outer shadow: shift, expand by spread, expand corner radii similarly.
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
    // Knock the border box out (see drawBoxShadow) so the shadow stays outside
    // the element and doesn't show through a transparent background.
    canvas_->save();
    canvas_->clipRRect(makeRRect(x, y, w, h, r), SkClipOp::kDifference, true);
    const SkRRect shadow = makeRRect(sx, sy, sw, sh, sr);
    // On GPU renderers, a shape the GPU cannot blur analytically goes through
    // the cached nine-patch instead of a CPU blur per draw (shadow_ninepatch.h).
    if (!(useShadowNinePatch() && blur > 0 && shadowNeedsNinePatch(shadow) &&
          drawBlurredRRectNinePatch(canvas_, shadow, blur / 2.0f, toSkColor(color))))
        canvas_->drawRRect(shadow, paint);
    canvas_->restore();
}

void SkiaCanvasRenderer::drawCircle(float cx, float cy, float r,
                                    Color fill, Color stroke, float strokeWidth) {
    if (!canvas_) return;
    if (fill.a > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style);
        paint.setAntiAlias(true);
        canvas_->drawCircle(cx, cy, r, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setStrokeWidth(strokeWidth);
        paint.setAntiAlias(true);
        canvas_->drawCircle(cx, cy, r, paint);
    }
}

void SkiaCanvasRenderer::drawEllipse(float cx, float cy, float rx, float ry,
                                     Color fill, Color stroke, float strokeWidth) {
    if (!canvas_) return;
    SkRect oval = SkRect::MakeXYWH(cx - rx, cy - ry, rx * 2, ry * 2);
    if (fill.a > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style);
        paint.setAntiAlias(true);
        canvas_->drawOval(oval, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setStrokeWidth(strokeWidth);
        paint.setAntiAlias(true);
        canvas_->drawOval(oval, paint);
    }
}

void SkiaCanvasRenderer::drawPath(std::string_view svgPathData,
                                  Color fill, Color stroke, float strokeWidth) {
    if (!canvas_ || svgPathData.empty()) return;
    auto pathOpt = SkParsePath::FromSVGString(std::string(svgPathData).c_str());
    if (!pathOpt) return;
    const SkPath& path = *pathOpt;
    if (fill.a > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style);
        paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setStrokeWidth(strokeWidth);
        paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
}

void SkiaCanvasRenderer::drawPolygon(std::span<const PointF> points,
                                     Color fill, Color stroke, float strokeWidth) {
    if (!canvas_ || points.size() < 2) return;
    SkPathBuilder builder;
    builder.moveTo(points[0].x, points[0].y);
    for (size_t i = 1; i < points.size(); i++)
        builder.lineTo(points[i].x, points[i].y);
    builder.close();
    SkPath path = builder.detach();
    if (fill.a > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(fill));
        paint.setStyle(SkPaint::kFill_Style);
        paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setStrokeWidth(strokeWidth);
        paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
}

void SkiaCanvasRenderer::drawPolyline(std::span<const PointF> points,
                                      Color stroke, float strokeWidth) {
    if (!canvas_ || points.size() < 2) return;
    SkPathBuilder builder;
    builder.moveTo(points[0].x, points[0].y);
    for (size_t i = 1; i < points.size(); i++)
        builder.lineTo(points[i].x, points[i].y);
    SkPath path = builder.detach();
    if (stroke.a > 0 && strokeWidth > 0) {
        SkPaint paint;
        paint.setColor(toSkColor(stroke));
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setStrokeWidth(strokeWidth);
        paint.setAntiAlias(true);
        canvas_->drawPath(path, paint);
    }
}

void SkiaCanvasRenderer::drawBoxShadow(float x, float y, float w, float h,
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
        float irx = std::max(0.0f, rx - spread);
        float iry = std::max(0.0f, ry - spread);

        float pad = blur * 2 + 100;
        SkRect outerRect = SkRect::MakeXYWH(x - pad, y - pad, w + pad * 2, h + pad * 2);

        SkPathBuilder pb;
        pb.addRect(outerRect);
        if (irx > 0 || iry > 0)
            pb.addRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(ix, iy, iw, ih), irx, iry));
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

    float sx = x + offsetX - spread;
    float sy = y + offsetY - spread;
    float sw = w + spread * 2;
    float sh = h + spread * 2;

    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(toSkColor(color));
    if (blur > 0) {
        paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur / 2.0f));
    }

    // Knock the border box out of the shadow: CSS paints an outer box-shadow
    // only outside the border box, so it never shows through a transparent
    // element background.
    canvas_->save();
    SkRect borderBox = SkRect::MakeXYWH(x, y, w, h);
    if (rx > 0 || ry > 0)
        canvas_->clipRRect(SkRRect::MakeRectXY(borderBox, rx, ry), SkClipOp::kDifference, true);
    else
        canvas_->clipRect(borderBox, SkClipOp::kDifference, true);

    if (rx > 0 || ry > 0) {
        const float orx = std::max(0.0f, rx + spread);
        const float ory = std::max(0.0f, ry + spread);
        canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(sx, sy, sw, sh), orx, ory), paint);
    } else {
        canvas_->drawRect(SkRect::MakeXYWH(sx, sy, sw, sh), paint);
    }
    canvas_->restore();
}

void SkiaCanvasRenderer::save() {
    if (canvas_) canvas_->save();
}

void SkiaCanvasRenderer::restore() {
    // Never below the level a partial raster's damage clip is held at.
    if (canvas_ && canvas_->getSaveCount() > minSaveCount_) canvas_->restore();
}

void SkiaCanvasRenderer::saveLayerAlpha(uint8_t alpha) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setAlphaf(alpha / 255.0f);
    canvas_->saveLayer(nullptr, &paint);
}

void SkiaCanvasRenderer::translate(float dx, float dy) {
    if (canvas_) canvas_->translate(dx, dy);
}

void SkiaCanvasRenderer::scale(float sx, float sy) {
    if (canvas_) canvas_->scale(sx, sy);
}

void SkiaCanvasRenderer::rotate(float degrees) {
    if (canvas_) canvas_->rotate(degrees);
}

void SkiaCanvasRenderer::saveLayerWithFilter(std::span<const CssFilterParams> filters,
                                             float x, float y, float w, float h) {
    if (!canvas_) return;
    SkPaint paint;
    auto imgFilter = BuildSkImageFilterChain(filters);
    paint.setImageFilter(imgFilter);
    SkRect bounds = SkRect::MakeXYWH(x, y, w, h);
    if (imgFilter) bounds = imgFilter->computeFastBounds(bounds);
    canvas_->saveLayer(SkCanvas::SaveLayerRec(&bounds, &paint));
}

void SkiaCanvasRenderer::drawBackdropFilter(std::span<const CssFilterParams> filters,
                                            float x, float y, float w, float h, const Radii& r,
                                            float opacity) {
    if (!canvas_) return;
    DrawSkBackdropFilter(canvas_, filters, makeRRect(x, y, w, h, r), opacity);
}

void SkiaCanvasRenderer::saveLayerWithBlend(BlendMode mode) {
    if (!canvas_) return;
    SkPaint paint;
    paint.setBlendMode(toSkBlendMode(mode));
    canvas_->saveLayer(nullptr, &paint);
}

void SkiaCanvasRenderer::saveLayerMask(MaskMode mode) {
    if (!canvas_) return;
    SkPaint paint;
    SetMaskLayerPaint(mode, paint);
    canvas_->saveLayer(nullptr, &paint);
}

void SkiaCanvasRenderer::saveLayerWithSvgFilter(std::span<const SvgFilterPrimitive> prims,
                                                std::span<const float> data,
                                                float x, float y, float w, float h) {
    if (!canvas_) return;
    const SkRect region = SkRect::MakeXYWH(x, y, w, h);
    SkPaint paint;
    paint.setImageFilter(BuildSvgFilterGraph(prims, data, region));
    canvas_->saveLayer(SkCanvas::SaveLayerRec(&region, &paint));
}

void SkiaCanvasRenderer::concat4x4(const float m[16]) {
    if (!canvas_) return;
    // Input is column-major (m[0..3] = col 0, ...). SkM44 takes 16 scalars in
    // ROW-major order via its 16-arg constructor.
    SkM44 mat(m[0], m[4], m[ 8], m[12],
              m[1], m[5], m[ 9], m[13],
              m[2], m[6], m[10], m[14],
              m[3], m[7], m[11], m[15]);
    canvas_->concat(mat);
}

void SkiaCanvasRenderer::concat(float a, float b, float c, float d, float e, float f) {
    if (!canvas_) return;
    SkMatrix m = SkMatrix::MakeAll(a, c, e,
                                   b, d, f,
                                   0, 0, 1);
    canvas_->concat(m);
}

void SkiaCanvasRenderer::setClip(float x, float y, float w, float h) {
    if (canvas_) canvas_->clipRect(SkRect::MakeXYWH(x, y, w, h));
}

void SkiaCanvasRenderer::resetClip() {
    if (!canvas_) return;
    if (canvas_->getSaveCount() > minSaveCount_) canvas_->restore();
    canvas_->save();
}

void SkiaCanvasRenderer::setClipPolygon(std::span<const render::PointF> points) {
    if (!canvas_ || points.empty()) return;
    SkPathBuilder pb;
    pb.moveTo(points[0].x, points[0].y);
    for (size_t i = 1; i < points.size(); ++i) {
        pb.lineTo(points[i].x, points[i].y);
    }
    pb.close();
    canvas_->clipPath(pb.detach(), SkClipOp::kIntersect, /*doAntiAlias=*/true);
}

void SkiaCanvasRenderer::fillLinearGradient(float x, float y, float w, float h,
                                            float startX, float startY, float endX, float endY,
                                            std::span<const ColorStop> stops, bool repeat) {
    paintLinearGradient(canvas_, x, y, w, h, startX, startY, endX, endY, stops, repeat);
}

void SkiaCanvasRenderer::fillRadialGradient(float x, float y, float w, float h,
                                            float cx, float cy, float rx, float ry,
                                            std::span<const ColorStop> stops, bool repeat) {
    paintRadialGradient(canvas_, x, y, w, h, cx, cy, rx, ry, stops, repeat);
}

void SkiaCanvasRenderer::fillConicGradient(float x, float y, float w, float h,
                                           float cx, float cy, float angleDeg,
                                           std::span<const ColorStop> stops, bool repeat) {
    paintConicGradient(canvas_, x, y, w, h, cx, cy, angleDeg, stops, repeat);
}

void SkiaCanvasRenderer::drawSvgPath(std::string_view d, PathFillRule rule,
                                     const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                     const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                     const StrokeStyle& ss, std::span<const float> dash) {
    paintSvgPath(canvas_, d, rule, fill, fillStops, stroke, strokeStops, ss, dash);
}

void SkiaCanvasRenderer::drawSvgText(std::string_view text, float x, float y, FontRef font,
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

void SkiaCanvasRenderer::drawSvgTextBlob(const SkTextBlob* blob, float x, float y,
                                         const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                         const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                         const StrokeStyle& ss, std::span<const float> dash) {
    paintSvgTextBlob(canvas_, blob, x, y, fill, fillStops, stroke, strokeStops, ss, dash);
}

void SkiaCanvasRenderer::clipSvgPath(std::string_view d, PathFillRule rule) {
    applySvgPathClip(canvas_, d, rule);
}

} // namespace bro::render
