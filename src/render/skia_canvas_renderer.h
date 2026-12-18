#pragma once

#include "render/renderer.h"
#include "render/font_fallback.h"
#include "render/font_family.h"
#include "render/image_cache.h"
#include "render/shaped_run.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkFont.h>
#include <include/core/SkFontMgr.h>
#include <include/core/SkFontStyle.h>
#include <include/core/SkSurface.h>
#include <include/core/SkTypeface.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::render {

/// Shared Skia-canvas implementation for SkiaRenderer (GPU/DDL) and
/// RasterRenderer (CPU). Subclasses manage surface lifecycle, clipping
/// precision, and GPU texture caching.
class SkiaCanvasRenderer : public Renderer {
public:
    SkiaCanvasRenderer() = default;
    ~SkiaCanvasRenderer() override;

    void clear(bromath::Color color) override;

    void drawRect(float x, float y, float w, float h, bromath::Color color) override;
    void drawRoundRect(float x, float y, float w, float h, float rx, float ry, bromath::Color color) override;
    void fillRect(float x, float y, float w, float h, bromath::Color color) override;
    void fillRoundRect(float x, float y, float w, float h, float rx, float ry, bromath::Color color) override;
    void fillRoundRectRadii(float x, float y, float w, float h,
                            const Radii& r, bromath::Color color) override;
    void drawRoundRectRadii(float x, float y, float w, float h,
                            const Radii& r, float strokeWidth, bromath::Color color) override;
    void setClipRRect(float x, float y, float w, float h, const Radii& r) override;
    void drawBoxShadowRadii(float x, float y, float w, float h, const Radii& r,
                            float offsetX, float offsetY,
                            float blur, float spread,
                            bromath::Color color, bool inset) override;

    void drawText(std::string_view text, float x, float y, FontRef font, bromath::Color color,
                  TextDirection direction = TextDirection::LTR) override;
    void drawTextEx(std::string_view text, float x, float y,
                    FontRef font, bromath::Color color,
                    float letterSpacing, float blur,
                    float wordSpacing = 0.0f,
                    TextDirection direction = TextDirection::LTR) override;
    TextMetrics measureText(std::string_view text, FontRef font,
                            TextDirection direction = TextDirection::LTR) override;

    void drawLine(float x1, float y1, float x2, float y2, bromath::Color color, float thickness) override;
    void drawImage(const void* data, size_t len, float x, float y, float w, float h,
                   uint64_t imageId) override;
    void drawPixelsRGBA(const uint8_t* rgba, int srcW, int srcH, int stride,
                        float x, float y, float w, float h) override;
    void drawSharedPixels(const SharedPixels& px, float sx, float sy, float sw, float sh,
                          float x, float y, float w, float h,
                          ImageSampling sampling = ImageSampling::Smooth) override;

    void drawCircle(float cx, float cy, float r,
                    bromath::Color fill, bromath::Color stroke, float strokeWidth) override;
    void drawEllipse(float cx, float cy, float rx, float ry,
                     bromath::Color fill, bromath::Color stroke, float strokeWidth) override;
    void drawPath(std::string_view svgPathData,
                  bromath::Color fill, bromath::Color stroke, float strokeWidth) override;
    void drawPolygon(std::span<const PointF> points,
                     bromath::Color fill, bromath::Color stroke, float strokeWidth) override;
    void drawPolyline(std::span<const PointF> points,
                      bromath::Color stroke, float strokeWidth) override;
    void drawSvgPath(std::string_view d, PathFillRule rule,
                     const GradientPaint& fill, std::span<const ColorStop> fillStops,
                     const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                     const StrokeStyle& strokeStyle, std::span<const float> dash) override;
    void drawSvgText(std::string_view text, float x, float y, FontRef font, TextDirection direction,
                     const GradientPaint& fill, std::span<const ColorStop> fillStops,
                     const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                     const StrokeStyle& strokeStyle, std::span<const float> dash) override;
    void drawSvgTextBlob(const SkTextBlob* blob, float x, float y,
                         const GradientPaint& fill, std::span<const ColorStop> fillStops,
                         const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                         const StrokeStyle& strokeStyle, std::span<const float> dash) override;
    void clipSvgPath(std::string_view d, PathFillRule rule) override;

    void drawBoxShadow(float x, float y, float w, float h,
                       float rx, float ry,
                       float offsetX, float offsetY,
                       float blur, float spread,
                       bromath::Color color, bool inset) override;

    void save() override;
    void restore() override;
    void saveLayerAlpha(uint8_t alpha) override;
    void translate(float dx, float dy) override;
    void scale(float sx, float sy) override;
    void rotate(float degrees) override;
    void concat(float a, float b, float c, float d, float e, float f) override;
    void concat4x4(const float m[16]) override;
    void saveLayerWithFilter(std::span<const CssFilterParams> filters,
                             float x, float y, float w, float h) override;
    void saveLayerWithBlend(BlendMode mode) override;
    void saveLayerMask(MaskMode mode) override;
    void saveLayerWithSvgFilter(std::span<const SvgFilterPrimitive> prims,
                                std::span<const float> data,
                                float x, float y, float w, float h) override;
    void drawBackdropFilter(std::span<const CssFilterParams> filters,
                            float x, float y, float w, float h, const Radii& r,
                            float opacity) override;

    bool registerCustomFont(const std::string& family, const FontBytes& bytes,
                            int weight, bool italic) override;

    void setClip(float x, float y, float w, float h) override;
    void resetClip() override;
    void setClipPolygon(std::span<const render::PointF> points) override;

    void fillLinearGradient(float x, float y, float w, float h,
                            float startX, float startY, float endX, float endY,
                            std::span<const ColorStop> stops, bool repeat = false) override;
    void fillRadialGradient(float x, float y, float w, float h,
                            float cx, float cy, float rx, float ry,
                            std::span<const ColorStop> stops, bool repeat = false) override;
    void fillConicGradient(float x, float y, float w, float h,
                           float cx, float cy, float angleDeg,
                           std::span<const ColorStop> stops, bool repeat = false) override;

    const ShapedRun* shapeText(std::string_view text, FontRef font,
                               bool disableLigatures = false,
                               TextDirection direction = TextDirection::LTR) override;
    TextShapingEngine* textEngine() override { return &shaper_; }
    bool drawTextBlob(const SkTextBlob* blob, float x, float y,
                      bromath::Color color, float blur) override;

    SkCanvas* getCanvas() const override { return canvas_; }
    SkSurface* surface() const override { return surface_.get(); }

protected:
    static SkColor toSkColor(bromath::Color c);
    virtual bool useShadowNinePatch() const { return false; }

    struct FontEntry {
        sk_sp<SkTypeface> typeface;
        std::unique_ptr<SkFont> font;
        SkFontStyle style;
    };
    struct FontKey {
        std::string family;
        float size;
        int weight;
        bool italic;
        bool geometric;
        bool operator==(const FontKey&) const = default;
    };
    struct FontKeyHash {
        size_t operator()(const FontKey& k) const noexcept {
            size_t h = std::hash<std::string>{}(k.family);
            auto mix = [&](size_t v) {
                h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            };
            mix(std::hash<float>{}(k.size));
            mix(std::hash<int>{}(k.weight));
            mix(std::hash<bool>{}(k.italic));
            mix(std::hash<bool>{}(k.geometric));
            return h;
        }
    };

    const FontEntry* getOrCreateFont(FontRef font);
    SkFontMgr* ensureFontMgr();

    sk_sp<SkSurface> surface_;
    SkCanvas* canvas_ = nullptr;
    // The save count restore()/resetClip() stop at: 2 while a damage clip is held.
    int minSaveCount_ = 1;

    // Decoded-image cache — see DecodedImageCache. Swept once per beginFrame().
    DecodedImageCache imageCache_;

    std::unordered_map<FontKey, FontEntry, FontKeyHash> fonts_;
    sk_sp<SkFontMgr> fontMgr_;
    FontFallbackCache fallbackCache_;
    // Private and unshared, on the same footing as fonts_/fallbackCache_ —
    // that is what keeps the data plane lock-free here.
    TextShapingEngine shaper_;
    // Custom font typefaces registered via @font-face
    // (one entry per face; getOrCreateFont runs CSS font matching over them).
    std::vector<CustomFontFace> customFonts_;
};

} // namespace bro::render
