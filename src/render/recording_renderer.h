#pragma once

#include "render/command_buffer.h"
#include "render/renderer.h"

#include <string>
#include <vector>

namespace bro::render {

// Implements `render::Renderer` with two modes:
//   1. Recording mode (buffer != null): every mutating call appends a
//      `DrawCommand` to the bound `CommandBuffer`. Variable-length payloads
//      (text, gradient stops, polygons, images, filter chains) are copied
//      into the buffer's arena so it is self-contained.
//   2. Passthrough mode (buffer == null): every call forwards to
//      `measureRenderer` directly. Used by the headless CPU path which
//      shares one DrawTraversal but sometimes paints straight to a Skia
//      surface without going through record/replay.
//
// Query calls (measureText, registerCustomFont) always delegate to
// `measureRenderer` — DrawTraversal needs real font metrics to lay out text.
//
// Each Cmd_DrawText embeds the full font descriptor (family/size/weight/
// italic). The replayer re-resolves it against its own renderer's font cache,
// so font state never has to cross thread boundaries.
//
// Thread-safe to record on one thread and replay on another, provided the
// caller does not mutate the buffer during replay (typical pattern: ping-pong
// two buffers, swap pointers under an atomic publish).
class RecordingRenderer final : public Renderer {
public:
    // `buffer` receives recorded commands (variable-length payloads copied
    // into its arena). `measureRenderer` services synchronous queries and
    // owns the real font handles — must outlive this RecordingRenderer.
    RecordingRenderer(CommandBuffer* buffer, Renderer* measureRenderer);

    // Reset the binding to a different buffer (e.g. when the engine swaps
    // back/front buffers between frames).
    void setBuffer(CommandBuffer* buffer) { buffer_ = buffer; }
    CommandBuffer* buffer() const { return buffer_; }

    // ---- Renderer overrides ----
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
    void drawBoxShadowRadii(float x, float y, float w, float h,
                            const Radii& r,
                            float offsetX, float offsetY,
                            float blur, float spread,
                            bromath::Color color, bool inset) override;

    void drawText(std::string_view text, float x, float y,
                  FontRef font, bromath::Color color,
                  TextDirection direction = TextDirection::LTR) override;
    // Shaping is a query like measureText: the measuring renderer's cache.
    const ShapedRun* shapeText(std::string_view text, FontRef font,
                               bool disableLigatures = false,
                               TextDirection direction = TextDirection::LTR) override {
        return measureRenderer_ ? measureRenderer_->shapeText(text, font, disableLigatures, direction)
                                : nullptr;
    }
    TextMetrics measureText(std::string_view text, FontRef font,
                            TextDirection direction = TextDirection::LTR) override;
    void drawTextEx(std::string_view text, float x, float y,
                    FontRef font, bromath::Color color,
                    float letterSpacing, float blur,
                    float wordSpacing = 0.0f,
                    TextDirection direction = TextDirection::LTR) override;

    bool registerCustomFont(const std::string& family, const FontBytes& bytes,
                            int weight, bool italic) override;

    void drawLine(float x1, float y1, float x2, float y2, bromath::Color color, float thickness) override;
    void drawImage(const void* data, size_t len, float x, float y, float w, float h,
                   uint64_t imageId = 0) override;
    void drawPixelsRGBA(const uint8_t* rgba,
                        int srcW, int srcH, int stride,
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
    void setClip(float x, float y, float w, float h) override;
    void resetClip() override;
    void setClipPolygon(std::span<const PointF> points) override;

    void fillLinearGradient(float x, float y, float w, float h,
                            float startX, float startY, float endX, float endY,
                            std::span<const ColorStop> stops, bool repeat = false) override;
    void fillRadialGradient(float x, float y, float w, float h,
                            float cx, float cy, float rx, float ry,
                            std::span<const ColorStop> stops, bool repeat = false) override;
    void fillConicGradient(float x, float y, float w, float h,
                           float cx, float cy, float angleDeg,
                           std::span<const ColorStop> stops, bool repeat = false) override;

    void beginFrame(int width, int height) override;
    void endFrame() override;

    // Layer break — emitted by DrawTraversal's layer-break callback where it
    // reaches separately composited content. Not on the Renderer interface;
    // the engine wires the callback to call this directly.
    void recordLayerBreak(const LayerSource& source, const LayerQuad& quad);
    // A boundary between HTML surfaces with no layer between them.
    void recordSurfaceBreak();

    // A span recorded into a buffer of its own, replayed in place
    // (Cmd_ReplaySpan). Nothing for an empty one.
    void recordSpan(std::shared_ptr<const CommandBuffer> span);

    // Inline canvas blit — system panels composite their canvas scene onto
    // the current surface instead of breaking into a separate layer.
    void recordBlitCanvasInline(void* canvasScene, float x, float y, float w, float h);

    // Saves and layers open, recorded into any buffer: zero where a pass can
    // go on into another buffer with nothing of this one's state left open.
    int openDepth() const { return depth_; }

private:
    CommandBuffer* buffer_;
    Renderer*      measureRenderer_;
    int            depth_ = 0;
};

} // namespace bro::render
