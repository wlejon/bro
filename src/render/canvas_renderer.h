#pragma once

#include "render/renderer.h"
#include "render/font_fallback.h"
#include "render/font_family.h"
#include "render/shaped_run.h"

#include "gfx/canvas.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace bro::render {

/// Drawing on a gfx::Canvas: what SurfaceRenderer and RasterRenderer share.
/// They say what the display list it writes is for, and draw it.
class CanvasRenderer : public Renderer {
public:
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
    void drawPicture(const gfx::ImageRef& picture, float sx, float sy, float sw, float sh,
                     float x, float y, float w, float h,
                     ImageSampling sampling = ImageSampling::Smooth) override;
    void drawPicturePattern(const gfx::ImageRef& tile, float tileW, float tileH, float x, float y, float w,
                            float h) override;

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
    void drawSvgTextBlob(const TextBlob* blob, float x, float y,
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

    void setFontFaces(FontFaces faces) override;
    FontFaces fontFaces() const override { return faces_; }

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
    bool drawTextBlob(const TextBlob* blob, float x, float y,
                      bromath::Color color, float blur) override;

    gfx::Canvas* canvas() override { return canvas_; }

protected:
    /// Draw into `list`, which is to be empty, until finishCanvas().
    void startCanvas(std::unique_ptr<gfx::DisplayList> list, int width, int height);
    /// Every save undone; the list drawn into, or null when there was none.
    std::unique_ptr<gfx::DisplayList> finishCanvas();

    // What is drawn on: startCanvas()'s, or one a subclass was given. Null: nothing.
    gfx::Canvas* canvas_ = nullptr;
    // The save count restore()/resetClip() stop at: 2 while a damage clip is held.
    int minSaveCount_ = 1;

private:
    struct FontKey {
        std::string family;
        float size;
        int weight;
        bool italic;
        bool geometric;
        std::string request;   // font_request.h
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
            if (!k.request.empty()) mix(std::hash<std::string>{}(k.request));
            return h;
        }
    };

    const gfx::Font& fontFor(const FontRef& font);
    void fillAndStroke(const gfx::Path& path, bromath::Color fill, bromath::Color stroke, float strokeWidth);
    void boxShadow(const gfx::RRect& box, float offsetX, float offsetY, float blur, float spread,
                   bromath::Color color, bool inset);

    std::unique_ptr<gfx::DisplayList> list_;
    std::optional<gfx::Canvas> own_;   // startCanvas()'s
    std::unordered_map<FontKey, gfx::Font, FontKeyHash> fonts_;
    // Private and unshared: that is what keeps the data plane lock-free here.
    FontFallbackCache fallbackCache_;
    TextShapingEngine shaper_;
    FontFaces faces_;
};

} // namespace bro::render
