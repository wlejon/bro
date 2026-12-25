#pragma once

// The page's painter (layout::DrawTraversal) drawing into a PDF: Renderer's
// calls as a Surface's. Text is measured and shaped by the renderer that laid the
// document out, so every line is as wide as its box.

#include "pdf/write/painter.h"
#include "render/renderer.h"
#include "render/shaped_run.h"

namespace bro::pdf::write {

/// The clusters of a shaped line, as the texts of its blob's glyphs.
std::vector<GlyphText> textsOf(std::string_view text, const std::vector<render::ShapedRun::ClusterInfo>& clusters);

class PdfRenderer final : public render::Renderer {
public:
    PdfRenderer(Surface& surface, render::Renderer& shaper) : p_(surface), shaper_(shaper), floor_(surface.saveCount()) {}

    void clear(bromath::Color color) override;
    void drawRect(float x, float y, float w, float h, bromath::Color color) override;
    void drawRoundRect(float x, float y, float w, float h, float rx, float ry, bromath::Color color) override;
    void fillRect(float x, float y, float w, float h, bromath::Color color) override;
    void fillRoundRect(float x, float y, float w, float h, float rx, float ry, bromath::Color color) override;
    void fillRoundRectRadii(float x, float y, float w, float h, const render::Radii& r, bromath::Color color) override;
    void drawRoundRectRadii(float x, float y, float w, float h, const render::Radii& r, float strokeWidth,
                            bromath::Color color) override;
    void setClipRRect(float x, float y, float w, float h, const render::Radii& r) override;
    void drawBoxShadow(float x, float y, float w, float h, float rx, float ry, float offsetX, float offsetY, float blur,
                       float spread, bromath::Color color, bool inset) override;
    void drawBoxShadowRadii(float x, float y, float w, float h, const render::Radii& r, float offsetX, float offsetY,
                            float blur, float spread, bromath::Color color, bool inset) override;

    void drawText(std::string_view text, float x, float y, render::FontRef font, bromath::Color color,
                  render::TextDirection direction = render::TextDirection::LTR) override;
    void drawTextEx(std::string_view text, float x, float y, render::FontRef font, bromath::Color color, float letterSpacing,
                    float blur, float wordSpacing = 0.0f,
                    render::TextDirection direction = render::TextDirection::LTR) override;
    bool drawTextBlob(const render::TextBlob* blob, float x, float y, bromath::Color color, float blur) override;
    render::TextMetrics measureText(std::string_view text, render::FontRef font,
                                    render::TextDirection direction = render::TextDirection::LTR) override {
        return shaper_.measureText(text, font, direction);
    }
    const render::ShapedRun* shapeText(std::string_view text, render::FontRef font, bool disableLigatures = false,
                                       render::TextDirection direction = render::TextDirection::LTR) override {
        return shaper_.shapeText(text, font, disableLigatures, direction);
    }
    render::TextShapingEngine* textEngine() override { return shaper_.textEngine(); }
    render::FontFaces fontFaces() const override { return shaper_.fontFaces(); }

    void drawLine(float x1, float y1, float x2, float y2, bromath::Color color, float thickness) override;
    void drawPicture(const gfx::ImageRef& picture, float sx, float sy, float sw, float sh, float x, float y, float w, float h,
                     render::ImageSampling sampling = render::ImageSampling::Smooth) override;
    void drawPicturePattern(const gfx::ImageRef& tile, float tileW, float tileH, float x, float y, float w,
                            float h) override;
    void drawCircle(float cx, float cy, float r, bromath::Color fill, bromath::Color stroke, float strokeWidth) override;
    void drawEllipse(float cx, float cy, float rx, float ry, bromath::Color fill, bromath::Color stroke,
                     float strokeWidth) override;
    void drawPath(std::string_view svgPathData, bromath::Color fill, bromath::Color stroke, float strokeWidth) override;
    void drawPolygon(std::span<const render::PointF> points, bromath::Color fill, bromath::Color stroke,
                     float strokeWidth) override;
    void drawPolyline(std::span<const render::PointF> points, bromath::Color stroke, float strokeWidth) override;
    void drawSvgPath(std::string_view d, render::PathFillRule rule, const render::GradientPaint& fill,
                     std::span<const render::ColorStop> fillStops, const render::GradientPaint& stroke,
                     std::span<const render::ColorStop> strokeStops, const render::StrokeStyle& strokeStyle,
                     std::span<const float> dash) override;
    void drawSvgText(std::string_view text, float x, float y, render::FontRef font, render::TextDirection direction,
                     const render::GradientPaint& fill, std::span<const render::ColorStop> fillStops,
                     const render::GradientPaint& stroke, std::span<const render::ColorStop> strokeStops,
                     const render::StrokeStyle& strokeStyle, std::span<const float> dash) override;
    void drawSvgTextBlob(const render::TextBlob* blob, float x, float y, const render::GradientPaint& fill,
                         std::span<const render::ColorStop> fillStops, const render::GradientPaint& stroke,
                         std::span<const render::ColorStop> strokeStops, const render::StrokeStyle& strokeStyle,
                         std::span<const float> dash) override;
    void clipSvgPath(std::string_view d, render::PathFillRule rule) override;

    void save() override { p_.save(); }
    void restore() override;
    void saveLayerAlpha(uint8_t alpha) override;
    void translate(float dx, float dy) override { p_.concat(gfx::Matrix::translate(dx, dy)); }
    void scale(float sx, float sy) override { p_.concat(gfx::Matrix::scale(sx, sy)); }
    void rotate(float degrees) override { p_.concat(gfx::Matrix::rotate(degrees * 0.017453292519943295f)); }
    void concat(float a, float b, float c, float d, float e, float f) override { p_.concat({a, b, c, d, e, f}); }
    void concat4x4(const float m[16]) override;
    void saveLayerWithFilter(std::span<const render::CssFilterParams> filters, float x, float y, float w, float h) override;
    void saveLayerWithBlend(render::BlendMode mode) override;
    void saveLayerMask(render::MaskMode mode) override;
    void saveLayerWithSvgFilter(std::span<const render::SvgFilterPrimitive> prims, std::span<const float> data, float x,
                                float y, float w, float h) override;
    void drawBackdropFilter(std::span<const render::CssFilterParams> filters, float x, float y, float w, float h,
                            const render::Radii& r, float opacity) override;
    void setClip(float x, float y, float w, float h) override;
    void resetClip() override;
    void setClipPolygon(std::span<const render::PointF> points) override;

    void fillLinearGradient(float x, float y, float w, float h, float startX, float startY, float endX, float endY,
                            std::span<const render::ColorStop> stops, bool repeat = false) override;
    void fillRadialGradient(float x, float y, float w, float h, float cx, float cy, float rx, float ry,
                            std::span<const render::ColorStop> stops, bool repeat = false) override;
    void fillConicGradient(float x, float y, float w, float h, float cx, float cy, float angleDeg,
                           std::span<const render::ColorStop> stops, bool repeat = false) override;

    void beginFrame(int, int) override {}
    void endFrame() override {}

private:
    void shapes(const gfx::Path& path, bromath::Color fill, bromath::Color stroke, float strokeWidth);
    void boxShadow(const gfx::RRect& box, float offsetX, float offsetY, float blur, float spread, bromath::Color color,
                   bool inset);
    void svgText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y,
                 const render::GradientPaint& fill, std::span<const render::ColorStop> fillStops,
                 const render::GradientPaint& stroke, std::span<const render::ColorStop> strokeStops,
                 const render::StrokeStyle& style, std::span<const float> dash);

    Surface& p_;
    render::Renderer& shaper_;
    int floor_;   // no restore() goes below what was saved before this
};

} // namespace bro::pdf::write
