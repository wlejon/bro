#include "render/recording_renderer.h"
#include "render/shaped_run.h"

#include <cassert>

namespace bro::render {

using bromath::Color;

RecordingRenderer::RecordingRenderer(CommandBuffer* buffer, Renderer* measureRenderer)
    : buffer_(buffer), measureRenderer_(measureRenderer) {}

void RecordingRenderer::clear(Color color) {
    if (!buffer_) { measureRenderer_->clear(color); return; }
    buffer_->append(Cmd_Clear{color});
}

void RecordingRenderer::drawRect(float x, float y, float w, float h, Color color) {
    if (!buffer_) { measureRenderer_->drawRect(x, y, w, h, color); return; }
    buffer_->append(Cmd_DrawRect{x, y, w, h, color});
}

void RecordingRenderer::drawRoundRect(float x, float y, float w, float h,
                                      float rx, float ry, Color color) {
    if (!buffer_) { measureRenderer_->drawRoundRect(x, y, w, h, rx, ry, color); return; }
    buffer_->append(Cmd_DrawRoundRect{x, y, w, h, rx, ry, color});
}

void RecordingRenderer::fillRect(float x, float y, float w, float h, Color color) {
    if (!buffer_) { measureRenderer_->fillRect(x, y, w, h, color); return; }
    buffer_->append(Cmd_FillRect{x, y, w, h, color});
}

void RecordingRenderer::fillRoundRect(float x, float y, float w, float h,
                                      float rx, float ry, Color color) {
    if (!buffer_) { measureRenderer_->fillRoundRect(x, y, w, h, rx, ry, color); return; }
    buffer_->append(Cmd_FillRoundRect{x, y, w, h, rx, ry, color});
}

void RecordingRenderer::fillRoundRectRadii(float x, float y, float w, float h,
                                           const Radii& r, Color color) {
    if (!buffer_) { measureRenderer_->fillRoundRectRadii(x, y, w, h, r, color); return; }
    buffer_->append(Cmd_FillRoundRectRadii{x, y, w, h, r, color});
}

void RecordingRenderer::drawRoundRectRadii(float x, float y, float w, float h,
                                           const Radii& r, float strokeWidth, Color color) {
    if (!buffer_) {
        measureRenderer_->drawRoundRectRadii(x, y, w, h, r, strokeWidth, color);
        return;
    }
    buffer_->append(Cmd_DrawRoundRectRadii{x, y, w, h, r, strokeWidth, color});
}

void RecordingRenderer::setClipRRect(float x, float y, float w, float h, const Radii& r) {
    if (!buffer_) { measureRenderer_->setClipRRect(x, y, w, h, r); return; }
    buffer_->append(Cmd_SetClipRRect{x, y, w, h, r});
}

void RecordingRenderer::drawBoxShadowRadii(float x, float y, float w, float h,
                                           const Radii& r,
                                           float offsetX, float offsetY,
                                           float blur, float spread,
                                           Color color, bool inset) {
    if (!buffer_) {
        measureRenderer_->drawBoxShadowRadii(x, y, w, h, r,
                                             offsetX, offsetY, blur, spread,
                                             color, inset);
        return;
    }
    buffer_->append(Cmd_DrawBoxShadowRadii{
        x, y, w, h, r, offsetX, offsetY, blur, spread, color, inset});
}

void RecordingRenderer::drawText(std::string_view text, float x, float y,
                                 FontRef font, Color color,
                                 TextDirection direction) {
    if (!buffer_) {
        measureRenderer_->drawText(text, x, y, font, color, direction);
        return;
    }
    drawTextEx(text, x, y, font, color, 0.0f, 0.0f, 0.0f, direction);
}

void RecordingRenderer::drawTextEx(std::string_view text, float x, float y,
                                   FontRef font, Color color,
                                   float letterSpacing, float blur,
                                   float wordSpacing, TextDirection direction) {
    if (!buffer_) {
        measureRenderer_->drawTextEx(text, x, y, font, color,
                                     letterSpacing, blur, wordSpacing, direction);
        return;
    }
    Cmd_DrawText cmd{};
    cmd.blobIndex = CommandBuffer::kNoTextBlob;
    // Shape at RECORD time, through the same renderer (and the same shaped-run
    // cache) that already served this string's measurement during layout. The
    // raster thread then replays an immutable blob: it does no shaping and no
    // font fallback, where before it re-did the fallback split for every draw.
    if (const ShapedRun* run = measureRenderer_->shapeText(text, font, letterSpacing != 0.0f,
                                                           direction)) {
        if (sk_sp<SkTextBlob> blob = run->makeBlob(Spacing{letterSpacing, wordSpacing})) {
            cmd.blobIndex = buffer_->pushTextBlob(std::move(blob));
        }
    }
    auto [tOff, tLen] = buffer_->pushString(text);
    cmd.textOffset = tOff;
    cmd.textLen = tLen;

    auto [fOff, fLen] = buffer_->pushString(font.family);
    cmd.familyOffset = fOff;
    cmd.familyLen = fLen;
    if (!font.features.empty()) {
        auto [ftOff, ftLen] = buffer_->pushString(font.features);
        cmd.featuresOffset = ftOff;
        cmd.featuresLen = ftLen;
    }
    cmd.fontSize = font.size;
    cmd.fontWeight = font.weight;
    cmd.fontItalic = font.italic;
    cmd.fontLigatures = font.ligatures;
    cmd.fontGeometric = font.geometric;

    cmd.x = x; cmd.y = y;
    cmd.color = color;
    cmd.letterSpacing = letterSpacing;
    cmd.wordSpacing = wordSpacing;
    cmd.blur = blur;
    buffer_->append(cmd);
}

TextMetrics RecordingRenderer::measureText(std::string_view text, FontRef font,
                                           TextDirection direction) {
    return measureRenderer_->measureText(text, font, direction);
}

bool RecordingRenderer::registerCustomFont(const std::string& family, const FontBytes& bytes,
                                           int weight, bool italic) {
    bool ok = measureRenderer_->registerCustomFont(family, bytes, weight, italic);
    if (ok) noteFontRegistered();
    return ok;
}

void RecordingRenderer::drawLine(float x1, float y1, float x2, float y2,
                                 Color color, float thickness) {
    if (!buffer_) { measureRenderer_->drawLine(x1, y1, x2, y2, color, thickness); return; }
    buffer_->append(Cmd_DrawLine{x1, y1, x2, y2, color, thickness});
}

void RecordingRenderer::drawImage(const void* data, size_t len,
                                  float x, float y, float w, float h,
                                  uint64_t imageId) {
    if (!buffer_) { measureRenderer_->drawImage(data, len, x, y, w, h, imageId); return; }
    Cmd_DrawImage cmd{};
    cmd.dataOffset = buffer_->pushBytes(data, len);
    cmd.dataLen = static_cast<uint32_t>(len);
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    cmd.imageId = imageId;
    buffer_->append(cmd);
}

void RecordingRenderer::drawPixelsRGBA(const uint8_t* rgba,
                                       int srcW, int srcH, int stride,
                                       float x, float y, float w, float h) {
    if (!buffer_) {
        measureRenderer_->drawPixelsRGBA(rgba, srcW, srcH, stride, x, y, w, h);
        return;
    }
    Cmd_DrawPixelsRGBA cmd{};
    const size_t bytes = static_cast<size_t>(srcH) * static_cast<size_t>(stride);
    cmd.pixelsOffset = buffer_->pushBytes(rgba, bytes);
    cmd.srcW = srcW; cmd.srcH = srcH; cmd.stride = stride;
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    buffer_->append(cmd);
}

void RecordingRenderer::drawSharedPixels(const SharedPixels& px, float sx, float sy, float sw, float sh,
                                         float x, float y, float w, float h,
                                         ImageSampling sampling) {
    if (!buffer_) {
        measureRenderer_->drawSharedPixels(px, sx, sy, sw, sh, x, y, w, h, sampling);
        return;
    }
    if (!px.data() || px.width <= 0 || px.height <= 0) return;
    buffer_->append(Cmd_DrawSharedPixels{buffer_->pushSharedPixels(px), sx, sy, sw, sh, x, y, w, h, sampling});
}

void RecordingRenderer::drawCircle(float cx, float cy, float r,
                                   Color fill, Color stroke, float strokeWidth) {
    if (!buffer_) {
        measureRenderer_->drawCircle(cx, cy, r, fill, stroke, strokeWidth);
        return;
    }
    buffer_->append(Cmd_DrawCircle{cx, cy, r, fill, stroke, strokeWidth});
}

void RecordingRenderer::drawEllipse(float cx, float cy, float rx, float ry,
                                    Color fill, Color stroke, float strokeWidth) {
    if (!buffer_) {
        measureRenderer_->drawEllipse(cx, cy, rx, ry, fill, stroke, strokeWidth);
        return;
    }
    buffer_->append(Cmd_DrawEllipse{cx, cy, rx, ry, fill, stroke, strokeWidth});
}

void RecordingRenderer::drawPath(std::string_view svgPathData,
                                 Color fill, Color stroke, float strokeWidth) {
    if (!buffer_) {
        measureRenderer_->drawPath(svgPathData, fill, stroke, strokeWidth);
        return;
    }
    Cmd_DrawPath cmd{};
    auto [off, len] = buffer_->pushString(svgPathData);
    cmd.pathOffset = off;
    cmd.pathLen = len;
    cmd.fill = fill; cmd.stroke = stroke; cmd.strokeWidth = strokeWidth;
    buffer_->append(cmd);
}

void RecordingRenderer::drawPolygon(std::span<const PointF> points,
                                    Color fill, Color stroke, float strokeWidth) {
    if (!buffer_) {
        measureRenderer_->drawPolygon(points, fill, stroke, strokeWidth);
        return;
    }
    Cmd_DrawPolygon cmd{};
    auto [off, count] = buffer_->pushSpan(points);
    cmd.pointsOffset = off;
    cmd.pointsLen = count;
    cmd.fill = fill; cmd.stroke = stroke; cmd.strokeWidth = strokeWidth;
    buffer_->append(cmd);
}

void RecordingRenderer::drawPolyline(std::span<const PointF> points,
                                     Color stroke, float strokeWidth) {
    if (!buffer_) {
        measureRenderer_->drawPolyline(points, stroke, strokeWidth);
        return;
    }
    Cmd_DrawPolyline cmd{};
    auto [off, count] = buffer_->pushSpan(points);
    cmd.pointsOffset = off;
    cmd.pointsLen = count;
    cmd.stroke = stroke; cmd.strokeWidth = strokeWidth;
    buffer_->append(cmd);
}

void RecordingRenderer::drawSvgPath(std::string_view d, PathFillRule rule,
                                    const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                    const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                    const StrokeStyle& strokeStyle, std::span<const float> dash) {
    if (!buffer_) {
        measureRenderer_->drawSvgPath(d, rule, fill, fillStops, stroke, strokeStops, strokeStyle, dash);
        return;
    }
    Cmd_DrawSvgPath cmd{};
    auto [poff, plen] = buffer_->pushString(d);
    cmd.pathOffset = poff; cmd.pathLen = plen;
    auto [foff, fcnt] = buffer_->pushSpan(fillStops);
    cmd.fillStopsOffset = foff; cmd.fillStopsLen = fcnt;
    auto [soff, scnt] = buffer_->pushSpan(strokeStops);
    cmd.strokeStopsOffset = soff; cmd.strokeStopsLen = scnt;
    auto [doff, dcnt] = buffer_->pushSpan(dash);
    cmd.dashArrOffset = doff; cmd.dashArrLen = dcnt;
    cmd.fill = fill; cmd.stroke = stroke; cmd.strokeStyle = strokeStyle; cmd.rule = rule;
    buffer_->append(cmd);
}

void RecordingRenderer::drawSvgText(std::string_view text, float x, float y, FontRef font,
                                    TextDirection direction,
                                    const GradientPaint& fill, std::span<const ColorStop> fillStops,
                                    const GradientPaint& stroke, std::span<const ColorStop> strokeStops,
                                    const StrokeStyle& strokeStyle, std::span<const float> dash) {
    if (!buffer_) {
        measureRenderer_->drawSvgText(text, x, y, font, direction, fill, fillStops, stroke, strokeStops,
                                      strokeStyle, dash);
        return;
    }
    // Shaped at record time, as drawTextEx does.
    const ShapedRun* run = measureRenderer_->shapeText(text, font, false, direction);
    if (!run) return;
    sk_sp<SkTextBlob> blob = run->makeBlob(Spacing{});
    if (!blob) return;
    Cmd_DrawSvgText cmd{};
    cmd.blobIndex = buffer_->pushTextBlob(std::move(blob));
    auto [toff, tlen] = buffer_->pushString(text);
    cmd.textOffset = toff; cmd.textLen = tlen;
    auto [ffoff, fflen] = buffer_->pushString(font.family);
    cmd.familyOffset = ffoff; cmd.familyLen = fflen;
    cmd.fontSize = font.size; cmd.fontWeight = font.weight; cmd.fontItalic = font.italic;
    cmd.direction = direction;
    auto [foff, fcnt] = buffer_->pushSpan(fillStops);
    cmd.fillStopsOffset = foff; cmd.fillStopsLen = fcnt;
    auto [soff, scnt] = buffer_->pushSpan(strokeStops);
    cmd.strokeStopsOffset = soff; cmd.strokeStopsLen = scnt;
    auto [doff, dcnt] = buffer_->pushSpan(dash);
    cmd.dashArrOffset = doff; cmd.dashArrLen = dcnt;
    cmd.x = x; cmd.y = y;
    cmd.fill = fill; cmd.stroke = stroke; cmd.strokeStyle = strokeStyle;
    buffer_->append(cmd);
}

void RecordingRenderer::clipSvgPath(std::string_view d, PathFillRule rule) {
    if (!buffer_) {
        measureRenderer_->clipSvgPath(d, rule);
        return;
    }
    Cmd_ClipSvgPath cmd{};
    auto [poff, plen] = buffer_->pushString(d);
    cmd.pathOffset = poff; cmd.pathLen = plen;
    cmd.rule = rule;
    buffer_->append(cmd);
}

void RecordingRenderer::drawBoxShadow(float x, float y, float w, float h,
                                      float rx, float ry,
                                      float offsetX, float offsetY,
                                      float blur, float spread,
                                      Color color, bool inset) {
    if (!buffer_) {
        measureRenderer_->drawBoxShadow(x, y, w, h, rx, ry,
                                        offsetX, offsetY, blur, spread,
                                        color, inset);
        return;
    }
    buffer_->append(Cmd_DrawBoxShadow{
        x, y, w, h, rx, ry, offsetX, offsetY, blur, spread, color, inset});
}

void RecordingRenderer::save() {
    if (!buffer_) { measureRenderer_->save(); return; }
    ++depth_;
    buffer_->append(Cmd_Save{});
}
void RecordingRenderer::restore() {
    if (!buffer_) { measureRenderer_->restore(); return; }
    --depth_;
    if (buffer_->foldLayerAlpha()) return;
    buffer_->append(Cmd_Restore{});
}
void RecordingRenderer::saveLayerAlpha(uint8_t alpha) {
    if (!buffer_) { measureRenderer_->saveLayerAlpha(alpha); return; }
    ++depth_;
    buffer_->noteLayer();
    buffer_->append(Cmd_SaveLayerAlpha{alpha});
}
void RecordingRenderer::translate(float dx, float dy) {
    if (!buffer_) { measureRenderer_->translate(dx, dy); return; }
    buffer_->append(Cmd_Translate{dx, dy});
}
void RecordingRenderer::scale(float sx, float sy) {
    if (!buffer_) { measureRenderer_->scale(sx, sy); return; }
    buffer_->append(Cmd_Scale{sx, sy});
}
void RecordingRenderer::rotate(float degrees) {
    if (!buffer_) { measureRenderer_->rotate(degrees); return; }
    buffer_->append(Cmd_Rotate{degrees});
}
void RecordingRenderer::concat(float a, float b, float c, float d, float e, float f) {
    if (!buffer_) { measureRenderer_->concat(a, b, c, d, e, f); return; }
    buffer_->append(Cmd_Concat{a, b, c, d, e, f});
}
void RecordingRenderer::concat4x4(const float m[16]) {
    if (!buffer_) { measureRenderer_->concat4x4(m); return; }
    Cmd_Concat4x4 cmd{};
    for (int i = 0; i < 16; ++i) cmd.m[i] = m[i];
    buffer_->append(cmd);
}
void RecordingRenderer::saveLayerWithFilter(std::span<const CssFilterParams> filters,
                                            float x, float y, float w, float h) {
    if (!buffer_) { measureRenderer_->saveLayerWithFilter(filters, x, y, w, h); return; }
    Cmd_SaveLayerWithFilter cmd{};
    auto [off, count] = buffer_->pushSpan(filters);
    cmd.filtersOffset = off;
    cmd.filtersLen = count;
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    ++depth_;
    buffer_->noteLayer();
    buffer_->append(cmd);
}
void RecordingRenderer::drawBackdropFilter(std::span<const CssFilterParams> filters,
                                           float x, float y, float w, float h, const Radii& r,
                                           float opacity) {
    if (!buffer_) { measureRenderer_->drawBackdropFilter(filters, x, y, w, h, r, opacity); return; }
    buffer_->noteBackdrop();
    Cmd_DrawBackdropFilter cmd{};
    auto [off, count] = buffer_->pushSpan(filters);
    cmd.filtersOffset = off;
    cmd.filtersLen = count;
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    cmd.r = r;
    cmd.opacity = opacity;
    buffer_->append(cmd);
}
void RecordingRenderer::saveLayerWithBlend(BlendMode mode) {
    if (!buffer_) { measureRenderer_->saveLayerWithBlend(mode); return; }
    ++depth_;
    buffer_->noteLayer();
    buffer_->append(Cmd_SaveLayerWithBlend{mode});
}
void RecordingRenderer::saveLayerMask(MaskMode mode) {
    if (!buffer_) { measureRenderer_->saveLayerMask(mode); return; }
    ++depth_;
    buffer_->noteLayer();
    buffer_->append(Cmd_SaveLayerMask{mode});
}
void RecordingRenderer::saveLayerWithSvgFilter(std::span<const SvgFilterPrimitive> prims,
                                               std::span<const float> data,
                                               float x, float y, float w, float h) {
    if (!buffer_) { measureRenderer_->saveLayerWithSvgFilter(prims, data, x, y, w, h); return; }
    Cmd_SaveLayerWithSvgFilter cmd{};
    auto [po, pn] = buffer_->pushSpan(prims);
    auto [dof, dn] = buffer_->pushSpan(data);
    cmd.primsOffset = po; cmd.primsLen = pn;
    cmd.dataOffset = dof; cmd.dataLen = dn;
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    ++depth_;
    buffer_->noteLayer();
    buffer_->append(cmd);
}
void RecordingRenderer::setClip(float x, float y, float w, float h) {
    if (!buffer_) { measureRenderer_->setClip(x, y, w, h); return; }
    buffer_->append(Cmd_SetClip{x, y, w, h});
}
void RecordingRenderer::resetClip() {
    if (!buffer_) { measureRenderer_->resetClip(); return; }
    buffer_->append(Cmd_ResetClip{});
}
void RecordingRenderer::setClipPolygon(std::span<const PointF> points) {
    if (!buffer_) { measureRenderer_->setClipPolygon(points); return; }
    Cmd_SetClipPolygon cmd{};
    auto [off, count] = buffer_->pushSpan(points);
    cmd.pointsOffset = off;
    cmd.pointsLen = count;
    buffer_->append(cmd);
}

void RecordingRenderer::fillLinearGradient(float x, float y, float w, float h,
                                           float startX, float startY,
                                           float endX, float endY,
                                           std::span<const ColorStop> stops,
                                           bool repeat) {
    if (!buffer_) {
        measureRenderer_->fillLinearGradient(x, y, w, h, startX, startY,
                                             endX, endY, stops, repeat);
        return;
    }
    Cmd_FillLinearGradient cmd{};
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    cmd.startX = startX; cmd.startY = startY; cmd.endX = endX; cmd.endY = endY;
    cmd.repeat = repeat ? 1u : 0u;
    auto [off, count] = buffer_->pushSpan(stops);
    cmd.stopsOffset = off;
    cmd.stopsLen = count;
    buffer_->append(cmd);
}

void RecordingRenderer::fillRadialGradient(float x, float y, float w, float h,
                                           float cx, float cy, float rx, float ry,
                                           std::span<const ColorStop> stops,
                                           bool repeat) {
    if (!buffer_) {
        measureRenderer_->fillRadialGradient(x, y, w, h, cx, cy, rx, ry, stops, repeat);
        return;
    }
    Cmd_FillRadialGradient cmd{};
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    cmd.cx = cx; cmd.cy = cy; cmd.rx = rx; cmd.ry = ry;
    cmd.repeat = repeat ? 1u : 0u;
    auto [off, count] = buffer_->pushSpan(stops);
    cmd.stopsOffset = off;
    cmd.stopsLen = count;
    buffer_->append(cmd);
}

void RecordingRenderer::fillConicGradient(float x, float y, float w, float h,
                                          float cx, float cy, float angleDeg,
                                          std::span<const ColorStop> stops,
                                          bool repeat) {
    if (!buffer_) {
        measureRenderer_->fillConicGradient(x, y, w, h, cx, cy, angleDeg, stops, repeat);
        return;
    }
    Cmd_FillConicGradient cmd{};
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    cmd.cx = cx; cmd.cy = cy; cmd.angleDeg = angleDeg;
    cmd.repeat = repeat ? 1u : 0u;
    auto [off, count] = buffer_->pushSpan(stops);
    cmd.stopsOffset = off;
    cmd.stopsLen = count;
    buffer_->append(cmd);
}

void RecordingRenderer::beginFrame(int width, int height) {
    if (!buffer_) { measureRenderer_->beginFrame(width, height); return; }
    buffer_->append(Cmd_BeginFrame{width, height});
}
void RecordingRenderer::endFrame() {
    if (!buffer_) { measureRenderer_->endFrame(); return; }
    buffer_->append(Cmd_EndFrame{});
}

void RecordingRenderer::recordLayerBreak(const LayerSource& source, const LayerQuad& quad) {
    buffer_->append(Cmd_LayerBreak{source, quad});
}

void RecordingRenderer::recordSurfaceBreak() {
    buffer_->append(Cmd_SurfaceBreak{});
}

void RecordingRenderer::recordSpan(std::shared_ptr<const CommandBuffer> span) {
    if (!span || span->commandCount() == 0) return;
    if (span->hasBackdrop()) buffer_->noteBackdrop();
    if (span->hasLayer()) buffer_->noteLayer();
    buffer_->append(Cmd_ReplaySpan{buffer_->pushSpanBuffer(std::move(span))});
}

void RecordingRenderer::recordBlitCanvasInline(void* canvasScene,
                                               float x, float y, float w, float h) {
    buffer_->append(Cmd_BlitCanvasInline{canvasScene, x, y, w, h});
}

} // namespace bro::render
