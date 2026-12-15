// CanvasScene: construction, the backing surface, and the recording half of
// the Canvas 2D API (rects, paths, transforms, images, pixel access, reset).
// Drawing state, paints and text are in canvas_scene_state.cpp; replay
// onto the surface is in canvas_scene_raster.cpp.

#include "canvas/canvas_scene.h"
#include "canvas/canvas_path.h"

#include <include/core/SkColorSpace.h>
#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSurface.h>
#include <include/core/SkBlendMode.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkRRect.h>

#include <cmath>
#include <cstring>
#include <algorithm>
#include <limits>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace bro::canvas {

namespace {

// ImageData is unpremultiplied and the surface premultiplied. The GPU converts
// in a shader with its own rounding (128 at alpha 128 comes back 127), so a
// GPU surface moves premultiplied bytes and the conversion runs on the CPU,
// the same SkConvertPixels the raster surface uses: put/get round trips are
// byte-identical either way.

// Reads `info` (unpremul) at (x, y) into dst. Pixels off the surface are left
// as dst had them.
bool readUnpremul(SkSurface* surface, const SkImageInfo& info, void* dst,
                  size_t rowBytes, int x, int y) {
    if (!surface->recordingContext())
        return surface->readPixels(info, dst, rowBytes, x, y);
    SkImageInfo premul = info.makeAlphaType(kPremul_SkAlphaType);
    std::vector<uint8_t> tmp(premul.computeByteSize(rowBytes));
    if (x != 0 || y != 0 || info.width() != surface->width() || info.height() != surface->height()) {
        SkPixmap(info, dst, rowBytes).readPixels(premul, tmp.data(), rowBytes);
    }
    if (!surface->readPixels(premul, tmp.data(), rowBytes, x, y)) return false;
    return SkPixmap(premul, tmp.data(), rowBytes).readPixels(info, dst, rowBytes);
}

// The image putImageData writes: premultiplied up front when the surface it
// lands on is a GPU one.
sk_sp<SkImage> putImageSource(const uint8_t* data, int w, int h, bool gpuSurface) {
    auto info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    const size_t rowBytes = static_cast<size_t>(w) * 4;
    if (!gpuSurface)
        return SkImages::RasterFromData(info, SkData::MakeWithCopy(data, rowBytes * h), rowBytes);
    SkImageInfo premul = info.makeAlphaType(kPremul_SkAlphaType);
    sk_sp<SkData> out = SkData::MakeUninitialized(rowBytes * h);
    if (!SkPixmap(info, data, rowBytes).readPixels(premul, out->writable_data(), rowBytes))
        return nullptr;
    return SkImages::RasterFromData(premul, std::move(out), rowBytes);
}

} // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

CanvasScene::State CanvasScene::defaultState() {
    // Black fill and stroke, the one piece of the default state the member
    // initializers cannot spell. Everything else is State's own defaults.
    State s;
    s.fillPaint.setAntiAlias(true);
    s.fillPaint.setStyle(SkPaint::kFill_Style);
    s.fillPaint.setColor(SK_ColorBLACK);

    s.strokePaint.setAntiAlias(true);
    s.strokePaint.setStyle(SkPaint::kStroke_Style);
    s.strokePaint.setColor(SK_ColorBLACK);
    s.strokePaint.setStrokeWidth(1.0f);
    return s;
}

CanvasScene::CanvasScene(render::Renderer* renderer)
    : renderer_(renderer)
{
    applyFont();
}

CanvasScene::~CanvasScene() {
    cleanup();
}

void CanvasScene::cleanup() {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    surface_.reset();
    adopted_.reset();
    surfWidth_ = surfHeight_ = 0;
    fontCache_.clear();
    shaper_.clear();
}

// ---------------------------------------------------------------------------
// Surface management
// ---------------------------------------------------------------------------

int CanvasScene::queryLayoutWidth() const {
    // Intrinsic bitmap size (canvas.width attribute) wins — the layout
    // thread can lag a frame or two behind JS attribute mutation, and
    // sourcing surface size from it would race draw commands recorded at
    // the new size against a still-old surface.
    int iw = intrinsicW_.load(std::memory_order_relaxed);
    if (iw > 0) return iw;
    if (layoutCb_) {
        float ox, oy, ow = 0, oh = 0;
        layoutCb_(layoutUd_, ox, oy, ow, oh);
        if (ow > 0) return static_cast<int>(ow);
    }
    return surfWidth_ > 0 ? surfWidth_ : 300;
}

int CanvasScene::queryLayoutHeight() const {
    int ih = intrinsicH_.load(std::memory_order_relaxed);
    if (ih > 0) return ih;
    if (layoutCb_) {
        float ox, oy, ow = 0, oh = 0;
        layoutCb_(layoutUd_, ox, oy, ow, oh);
        if (oh > 0) return static_cast<int>(oh);
    }
    return surfHeight_ > 0 ? surfHeight_ : 150;
}

bool CanvasScene::isOrphaned() const {
    return detachedCb_ && backingElementAlive() && detachedCb_(detachedUd_);
}

void CanvasScene::ensureSurface(int w, int h, bool forceRaster, bool checkOrphaned) {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    static constexpr uint64_t kMaxSurfacePixels = 1ull << 28; // 256M pixels (~1 GiB RGBA8)
    if (w <= 0 || h <= 0 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > kMaxSurfacePixels) {
        surface_.reset();
        surfWidth_ = 0;
        surfHeight_ = 0;
        return;
    }
    if (surface_ && surfWidth_ == w && surfHeight_ == h) return;

    auto lock = lockGpu();
    bool isResize = (surface_.surface != nullptr);
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
    snapshotImage_.reset();

    surfWidth_ = w;
    surfHeight_ = h;
    const bool useRaster = !gpu() || preferRaster_ || forceRaster || (checkOrphaned && isOrphaned());
    gpuRefused_ = false;
    if (!useRaster) surface_ = gpu()->makeSurface(w, h);
    // Refused on the GPU (past the device's image size: a 23232 px wide strip
    // of a mix on a 16384 px Apple GPU): the canvas draws in memory instead,
    // as a browser's oversize canvas does, rather than drawing nothing.
    if (!useRaster && !surface_) gpuRefused_ = true;
    if (useRaster || gpuRefused_) surface_ = render::LayerSurface(
        SkSurfaces::Raster(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType)), nullptr);

    // Clear to transparent (canvas default)
    if (surface_) {
        // The drawing state's clip and transform live one save level above
        // the SkCanvas's base, so that kReset can drop a clip() made outside
        // any save() by restoring to the base and opening the level again —
        // SkCanvas has no other way to take a clip back.
        unfinished_ = surface_.isGpu();
        surface_.surface->getCanvas()->save();
        surface_.surface->getCanvas()->clear(SK_ColorTRANSPARENT);
        dirty_ = true;
        snapshotValid_ = false;
        snapshotPremulValid_ = false;
        snapshotImageValid_ = false;
    }
}

SkCanvas* CanvasScene::skCanvas(bool forceRaster, bool checkOrphaned) {
    int w = queryLayoutWidth();
    int h = queryLayoutHeight();
    ensureSurface(w, h, forceRaster, checkOrphaned);
    return surface_ ? surface_.surface->getCanvas() : nullptr;
}

// ---------------------------------------------------------------------------
// Drawing methods
// ---------------------------------------------------------------------------

void CanvasScene::fillRect(float x, float y, float w, float h) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kFillRect;
    cmd.paint = makeFillPaint();
    cmd.p[0] = x; cmd.p[1] = y; cmd.p[2] = w; cmd.p[3] = h;
    recordDraw(std::move(cmd));
}

void CanvasScene::strokeRect(float x, float y, float w, float h) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kStrokeRect;
    cmd.paint = makeStrokePaint();
    cmd.p[0] = x; cmd.p[1] = y; cmd.p[2] = w; cmd.p[3] = h;
    recordDraw(std::move(cmd));
}

void CanvasScene::clearRect(float x, float y, float w, float h) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kClearRect;
    cmd.p[0] = x; cmd.p[1] = y; cmd.p[2] = w; cmd.p[3] = h;
    commands_.push_back(std::move(cmd));
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
}

// ---------------------------------------------------------------------------
// Path API
// ---------------------------------------------------------------------------

void CanvasScene::beginPath() {
    pathBuilder_.reset();
}

void CanvasScene::moveTo(float x, float y) {
    pathBuilder_.moveTo(x, y);
}

void CanvasScene::lineTo(float x, float y) {
    openedAt(pathBuilder_, x, y).lineTo(x, y);
}

void CanvasScene::polyline(const float* coords, int numPoints) {
    if (!coords || numPoints < 1 || numPoints > (std::numeric_limits<int>::max() / 2)) return;
    pathBuilder_.moveTo(coords[0], coords[1]);
    for (int i = 1; i < numPoints; ++i) {
        const size_t idx = static_cast<size_t>(i) * 2;
        pathBuilder_.lineTo(coords[idx], coords[idx + 1]);
    }
}

void CanvasScene::closePath() {
    pathBuilder_.close();
}

void CanvasScene::stroke() {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kStrokePath;
    cmd.paint = makeStrokePaint();
    cmd.path = pathBuilder_.snapshot();
    recordDraw(std::move(cmd));
}

void CanvasScene::stroke(const SkPath& path) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kStrokePath;
    cmd.paint = makeStrokePaint();
    cmd.path = path;
    recordDraw(std::move(cmd));
}

void CanvasScene::fill(const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kFillPath;
    cmd.paint = makeFillPaint();
    cmd.path = pathBuilder_.snapshot();
    if (fillRule == "evenodd") {
        cmd.path.setFillType(SkPathFillType::kEvenOdd);
    } else {
        cmd.path.setFillType(SkPathFillType::kWinding);
    }
    recordDraw(std::move(cmd));
}

void CanvasScene::fill(const SkPath& path, const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kFillPath;
    cmd.paint = makeFillPaint();
    cmd.path = path;
    if (fillRule == "evenodd") {
        cmd.path.setFillType(SkPathFillType::kEvenOdd);
    } else {
        cmd.path.setFillType(SkPathFillType::kWinding);
    }
    recordDraw(std::move(cmd));
}

void CanvasScene::clip(const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kClipPath;
    cmd.path = pathBuilder_.snapshot();
    if (fillRule == "evenodd") {
        cmd.path.setFillType(SkPathFillType::kEvenOdd);
    } else {
        cmd.path.setFillType(SkPathFillType::kWinding);
    }
    commands_.push_back(std::move(cmd));
}

void CanvasScene::clip(const SkPath& path, const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kClipPath;
    cmd.path = path;
    if (fillRule == "evenodd") {
        cmd.path.setFillType(SkPathFillType::kEvenOdd);
    } else {
        cmd.path.setFillType(SkPathFillType::kWinding);
    }
    commands_.push_back(std::move(cmd));
}

void CanvasScene::arc(float cx, float cy, float radius, float startAngle, float endAngle, bool acw) {
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(radius) ||
        !std::isfinite(startAngle) || !std::isfinite(endAngle)) return;
    float startDeg = startAngle * 180.0f / static_cast<float>(M_PI);
    float endDeg = endAngle * 180.0f / static_cast<float>(M_PI);

    float sweep = endDeg - startDeg;
    if (!acw && sweep >= 360.0f) {
        sweep = 360.0f;
    } else if (acw && sweep <= -360.0f) {
        sweep = -360.0f;
    } else {
        sweep = std::fmod(sweep, 360.0f);
        if (acw && sweep > 0.0f) sweep -= 360.0f;
        else if (!acw && sweep < 0.0f) sweep += 360.0f;
    }

    SkRect oval = SkRect::MakeXYWH(cx - radius, cy - radius, radius * 2, radius * 2);

    // Line from current point to start of arc (or moveTo if no current point)
    float sx = cx + radius * std::cos(startAngle);
    float sy = cy + radius * std::sin(startAngle);

    openedAt(pathBuilder_, sx, sy).lineTo(sx, sy);

    // Skia treats exactly ±360° sweep as degenerate (start==end).
    // For full circles, use addOval instead.
    if (std::abs(sweep) >= 360.0f) {
        pathBuilder_.addOval(oval, acw ? SkPathDirection::kCCW : SkPathDirection::kCW);
    } else {
        pathBuilder_.arcTo(oval, startDeg, sweep, false);
    }
}

void CanvasScene::arcTo(float x1, float y1, float x2, float y2, float radius) {
    openedAt(pathBuilder_, x1, y1).arcTo(SkPoint::Make(x1, y1), SkPoint::Make(x2, y2), radius);
}

void CanvasScene::bezierCurveTo(float cp1x, float cp1y, float cp2x, float cp2y, float x, float y) {
    openedAt(pathBuilder_, cp1x, cp1y).cubicTo(cp1x, cp1y, cp2x, cp2y, x, y);
}

void CanvasScene::quadraticCurveTo(float cpx, float cpy, float x, float y) {
    openedAt(pathBuilder_, cpx, cpy).quadTo(cpx, cpy, x, y);
}

void CanvasScene::ellipse(float cx, float cy, float rx, float ry, float rotation,
                          float startAngle, float endAngle, bool acw) {
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(rx) || !std::isfinite(ry) ||
        !std::isfinite(rotation) || !std::isfinite(startAngle) || !std::isfinite(endAngle)) return;
    float startDeg = startAngle * 180.0f / static_cast<float>(M_PI);
    float endDeg = endAngle * 180.0f / static_cast<float>(M_PI);
    float sweep = endDeg - startDeg;
    if (!acw && sweep >= 360.0f) {
        sweep = 360.0f;
    } else if (acw && sweep <= -360.0f) {
        sweep = -360.0f;
    } else {
        sweep = std::fmod(sweep, 360.0f);
        if (acw && sweep > 0.0f) sweep -= 360.0f;
        else if (!acw && sweep < 0.0f) sweep += 360.0f;
    }

    // Build a temporary path for the ellipse arc, then transform and extend
    // the current subpath (Canvas 2D spec: lineTo start point if subpath open).
    SkPathBuilder tmp;
    SkRect oval = SkRect::MakeXYWH(-rx, -ry, rx * 2, ry * 2);
    float sx = rx * std::cos(startAngle);
    float sy = ry * std::sin(startAngle);
    tmp.moveTo(sx, sy);
    // Skia treats exactly ±360° sweep as degenerate; split full ellipses into
    // two 180° arcs from startAngle so the start/end point matches startAngle.
    if (std::abs(sweep) >= 360.0f) {
        const float half = acw ? -180.0f : 180.0f;
        tmp.arcTo(oval, startDeg, half, false);
        tmp.arcTo(oval, startDeg + half, half, false);
    } else {
        tmp.arcTo(oval, startDeg, sweep, false);
    }

    SkPath tmpPath = tmp.detach();
    SkMatrix mat;
    mat.setRotate(rotation * 180.0f / static_cast<float>(M_PI));
    mat.postTranslate(cx, cy);
    tmpPath = tmpPath.makeTransform(mat);

    const float cosR = std::cos(rotation), sinR = std::sin(rotation);
    const float wsx = cx + sx * cosR - sy * sinR;
    const float wsy = cy + sx * sinR + sy * cosR;
    openedAt(pathBuilder_, wsx, wsy).lineTo(wsx, wsy);
    pathBuilder_.addPath(tmpPath, SkPath::kExtend_AddPathMode);
}

void CanvasScene::rect(float x, float y, float w, float h) {
    pathBuilder_.addRect(SkRect::MakeXYWH(x, y, w, h));
}

void CanvasScene::roundRect(float x, float y, float w, float h, const SkVector radii[4]) {
    SkRRect rrect;
    SkRect r = SkRect::MakeXYWH(x, y, w, h).makeSorted();
    rrect.setRectRadii(r, radii);
    pathBuilder_.addRRect(rrect);
}

// Expects (x, y) already mapped into path space by the caller (host_canvas2d.cpp
// applies the inverse CTM before calling here).
bool CanvasScene::isPointInPath(float x, float y, const std::string& fillRule) {
    SkPath p = pathBuilder_.snapshot();
    if (fillRule == "evenodd") {
        p.setFillType(SkPathFillType::kEvenOdd);
    } else {
        p.setFillType(SkPathFillType::kWinding);
    }
    return p.contains(x, y);
}

bool CanvasScene::isPointInPath(const SkPath& path, float x, float y, const std::string& fillRule) {
    SkPath p = path;
    if (fillRule == "evenodd") {
        p.setFillType(SkPathFillType::kEvenOdd);
    } else {
        p.setFillType(SkPathFillType::kWinding);
    }
    return p.contains(x, y);
}

// ---------------------------------------------------------------------------
// Transform
// ---------------------------------------------------------------------------

void CanvasScene::save() {
    static constexpr size_t kMaxSaveDepth = 1024;
    if (stateStack_.size() >= kMaxSaveDepth) return;
    stateStack_.push_back(state_);
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kSave;
    commands_.push_back(std::move(cmd));
}

void CanvasScene::restore() {
    // restore() with nothing saved does nothing, and must not record a
    // kRestore either: the replay would pop the save level the drawing
    // state's own clip lives on (see ensureSurface).
    if (stateStack_.empty()) return;
    state_ = stateStack_.back();
    stateStack_.pop_back();
    applyFont();
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kRestore;
    commands_.push_back(std::move(cmd));
}

void CanvasScene::translate(float tx, float ty) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kTranslate;
    cmd.p[0] = tx; cmd.p[1] = ty;
    commands_.push_back(std::move(cmd));
}

void CanvasScene::rotate(float angle) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kRotate;
    cmd.p[0] = angle * 180.0f / static_cast<float>(M_PI);
    commands_.push_back(std::move(cmd));
}

void CanvasScene::scale(float sx, float sy) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kScale;
    cmd.p[0] = sx; cmd.p[1] = sy;
    commands_.push_back(std::move(cmd));
}

void CanvasScene::setTransform(float a, float b, float c, float d, float e, float f) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kSetTransform;
    cmd.p[0] = a; cmd.p[1] = b; cmd.p[2] = c;
    cmd.p[3] = d; cmd.p[4] = e; cmd.p[5] = f;
    commands_.push_back(std::move(cmd));
}

void CanvasScene::resetTransform() {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kResetTransform;
    commands_.push_back(std::move(cmd));
}

void CanvasScene::transform(float a, float b, float c, float d, float e, float f) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kConcatTransform;
    cmd.p[0] = a; cmd.p[1] = b; cmd.p[2] = c;
    cmd.p[3] = d; cmd.p[4] = e; cmd.p[5] = f;
    commands_.push_back(std::move(cmd));
}

// ---------------------------------------------------------------------------
// Image drawing
// ---------------------------------------------------------------------------

void CanvasScene::drawImage(const void* rgbaData, int imgW, int imgH,
                            float sx, float sy, float sw, float sh,
                            float dx, float dy, float dw, float dh) {
    if (!rgbaData || imgW <= 0 || imgH <= 0 ||
        static_cast<uint64_t>(imgW) * static_cast<uint64_t>(imgH) > (1ull << 28))
        return;

    const size_t rowBytes = static_cast<size_t>(imgW) * 4;
    const size_t totalBytes = rowBytes * static_cast<size_t>(imgH);
    auto info = SkImageInfo::Make(imgW, imgH, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    sk_sp<SkData> data = SkData::MakeWithCopy(rgbaData, totalBytes);
    auto img = SkImages::RasterFromData(info, data, rowBytes);
    if (!img) return;

    CanvasCmd cmd;
    cmd.type = CanvasCmd::kDrawImage;
    cmd.paint = makeImagePaint();
    cmd.img = std::move(img);
    cmd.src = SkRect::MakeXYWH(sx, sy, sw, sh);
    cmd.dst = SkRect::MakeXYWH(dx, dy, dw, dh);
    cmd.samp = imageSampling();
    recordDraw(std::move(cmd));
}

// ---------------------------------------------------------------------------
// Pixel manipulation
// ---------------------------------------------------------------------------

std::vector<uint8_t> CanvasScene::getImageData(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > (1ull << 28))
        return {};
    const size_t rowBytes = static_cast<size_t>(w) * 4;
    std::vector<uint8_t> pixels(rowBytes * static_cast<size_t>(h), 0);

    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    auto info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    readCanvasPixels(info, pixels.data(), rowBytes, x, y);
    return pixels;
}

bool CanvasScene::readCanvasPixels(const SkImageInfo& info, void* dst, size_t rowBytes, int x, int y) {
    if (adopted_) {
        // Premultiplied on the GPU, converted here, as readUnpremul does.
        GrDirectContext* ctx = nullptr;
        if (adopted_->isTextureBacked()) {
            render::SkiaGpu* g = gpu();
            if (!g) return false;
            ctx = g->context();
        }
        SkImageInfo premul = info.makeAlphaType(kPremul_SkAlphaType);
        std::vector<uint8_t> tmp(premul.computeByteSize(rowBytes));
        SkPixmap(info, dst, rowBytes).readPixels(premul, tmp.data(), rowBytes);
        if (!adopted_->readPixels(ctx, premul, tmp.data(), rowBytes, x, y)) return false;
        return SkPixmap(premul, tmp.data(), rowBytes).readPixels(info, dst, rowBytes);
    }
    if (!surface_) return false;
    unfinished_ = surface_.isGpu();  // the readback moves the image out of its sampled layout
    return readUnpremul(surface_.surface.get(), info, dst, rowBytes, x, y);
}

sk_sp<SkImage> CanvasScene::displayImage() const {
    if (adopted_) return adopted_;
    return surface_ ? surface_.surface->makeImageSnapshot() : nullptr;
}

void CanvasScene::drawImage(sk_sp<SkImage> img,
                            float sx, float sy, float sw, float sh,
                            float dx, float dy, float dw, float dh,
                            std::shared_ptr<render::GpuImageUpload> upload) {
    if (!img) return;
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kDrawImage;
    cmd.paint = makeImagePaint();
    cmd.img = std::move(img);
    cmd.src = SkRect::MakeXYWH(sx, sy, sw, sh);
    cmd.dst = SkRect::MakeXYWH(dx, dy, dw, dh);
    cmd.samp = imageSampling();
    if (gpu()) cmd.upload = std::move(upload);
    recordDraw(std::move(cmd));
}

void CanvasScene::putImage(sk_sp<SkImage> img, std::shared_ptr<render::GpuImageUpload> upload) {
    if (!img) return;
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kAdoptImage;
    cmd.paint.setBlendMode(SkBlendMode::kSrc);
    cmd.img = std::move(img);
    if (gpu()) cmd.upload = std::move(upload);
    commands_.push_back(std::move(cmd));
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
}

sk_sp<SkImage> CanvasScene::snapshotImage() {
    if (snapshotImageValid_ && snapshotImage_) return snapshotImage_;

    int w = queryLayoutWidth();
    int h = queryLayoutHeight();
    if (w <= 0 || h <= 0 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > (1ull << 28))
        return nullptr;

    // A copy of the pixels, so the image stays what the canvas showed when it
    // was taken (and is a CPU image any thread may drop). An undrawn canvas
    // gets its (transparent) surface made to read from.
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    if (!surface_ && !adopted_) skCanvas();
    const size_t rowBytes = static_cast<size_t>(w) * 4;
    auto info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    snapshot_.assign(rowBytes * static_cast<size_t>(h), 0);
    if (!readCanvasPixels(info, snapshot_.data(), rowBytes, 0, 0)) {
        snapshot_.clear();
        snapshotValid_ = false;
        snapshotImageValid_ = false;
        return nullptr;
    }
    snapshotW_ = w;
    snapshotH_ = h;
    snapshotValid_ = true;
    auto data = SkData::MakeWithCopy(snapshot_.data(), snapshot_.size());
    snapshotImage_ = SkImages::RasterFromData(info, data, rowBytes);
    snapshotImageValid_ = static_cast<bool>(snapshotImage_);
    return snapshotImage_;
}

const uint8_t* CanvasScene::snapshotPixels(int w, int h) {
    if (isOrphaned()) preferRaster_ = true;
    if (snapshotValid_ && snapshotW_ == w && snapshotH_ == h && !snapshot_.empty()) {
        return snapshot_.data();
    }
    if (w <= 0 || h <= 0 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > (1ull << 28)) {
        snapshotValid_ = false;
        return nullptr;
    }

    // A canvas nothing has drawn to yet has no surface
    // (flushCommands creates it only for a command); its bitmap is still
    // transparent black of its size, so make the surface to read that from.
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    if (!surface_ && !adopted_) skCanvas();
    if (!surface_ && !adopted_) {
        snapshotValid_ = false;
        return nullptr;
    }
    const size_t rowBytes = static_cast<size_t>(w) * 4;
    auto info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    snapshot_.assign(rowBytes * static_cast<size_t>(h), 0);
    if (!readCanvasPixels(info, snapshot_.data(), rowBytes, 0, 0)) {
        snapshot_.clear();
        snapshotValid_ = false;
        return nullptr;
    }
    snapshotW_ = w;
    snapshotH_ = h;
    snapshotValid_ = true;
    return snapshot_.data();
}

const uint8_t* CanvasScene::snapshotPremulPixels(int w, int h) {
    if (isOrphaned()) preferRaster_ = true;
    if (w <= 0 || h <= 0 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > (1ull << 28)) {
        snapshotPremulValid_ = false;
        return nullptr;
    }
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    if (!surface_ && !adopted_) skCanvas();
    if (!surface_ && !adopted_) {
        snapshotPremulValid_ = false;
        return nullptr;
    }
    if (!adopted_ && surface_ && !surface_.isGpu()) {
        SkPixmap pm;
        if (surface_.surface->peekPixels(&pm) &&
            pm.colorType() == kRGBA_8888_SkColorType &&
            pm.alphaType() == kPremul_SkAlphaType &&
            pm.width() == w && pm.height() == h &&
            pm.rowBytes() == static_cast<size_t>(w) * 4) {
            return static_cast<const uint8_t*>(pm.addr());
        }
    }
    if (snapshotPremulValid_ && snapshotPremulW_ == w && snapshotPremulH_ == h && !snapshotPremul_.empty()) {
        return snapshotPremul_.data();
    }
    auto info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    const size_t rowBytes = static_cast<size_t>(w) * 4;
    snapshotPremul_.assign(rowBytes * static_cast<size_t>(h), 0);
    bool ok = false;
    if (adopted_) {
        GrDirectContext* ctx = nullptr;
        if (adopted_->isTextureBacked()) {
            render::SkiaGpu* g = gpu();
            if (!g) return nullptr;
            ctx = g->context();
        }
        ok = adopted_->readPixels(ctx, info, snapshotPremul_.data(), rowBytes, 0, 0);
    } else if (surface_) {
        unfinished_ = surface_.isGpu();
        ok = surface_.surface->readPixels(info, snapshotPremul_.data(), rowBytes, 0, 0);
    }
    if (!ok) {
        snapshotPremul_.clear();
        snapshotPremulValid_ = false;
        return nullptr;
    }
    snapshotPremulW_ = w;
    snapshotPremulH_ = h;
    snapshotPremulValid_ = true;
    return snapshotPremul_.data();
}

void CanvasScene::putImageData(const uint8_t* data, int w, int h, int dx, int dy) {
    putImageData(data, w, h, dx, dy, 0, 0, w, h);
}

void CanvasScene::putImageData(const uint8_t* data, int w, int h, int dx, int dy,
                               int dirtyX, int dirtyY, int dirtyWidth, int dirtyHeight) {
    static constexpr uint64_t kMaxImageDataPixels = 1ull << 28;
    if (!data || w <= 0 || h <= 0 ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > kMaxImageDataPixels) return;

    // The dirty rectangle is a script's four numbers: clamp it in 64 bits, so
    // an edge near INT_MAX cannot overflow on the way into [0, w] x [0, h].
    int64_t rx = dirtyX, ry = dirtyY, rw = dirtyWidth, rh = dirtyHeight;
    if (rw < 0) { rx += rw; rw = -rw; }
    if (rh < 0) { ry += rh; rh = -rh; }
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rx + rw > w) rw = w - rx;
    if (ry + rh > h) rh = h - ry;
    if (rw <= 0 || rh <= 0) return;
    dirtyX = static_cast<int>(rx);
    dirtyY = static_cast<int>(ry);
    dirtyWidth = static_cast<int>(rw);
    dirtyHeight = static_cast<int>(rh);

    auto img = putImageSource(data, w, h, gpu() != nullptr);
    if (!img) return;

    // putImageData ignores transforms and compositing — write directly
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kPutImageData;
    cmd.paint.setBlendMode(SkBlendMode::kSrc);
    cmd.img = std::move(img);
    cmd.p[0] = static_cast<float>(dx);
    cmd.p[1] = static_cast<float>(dy);
    if (dirtyX != 0 || dirtyY != 0 || dirtyWidth != w || dirtyHeight != h) {
        cmd.src = SkRect::MakeXYWH(static_cast<float>(dirtyX), static_cast<float>(dirtyY),
                                  static_cast<float>(dirtyWidth), static_cast<float>(dirtyHeight));
        cmd.dst = SkRect::MakeXYWH(static_cast<float>(static_cast<int64_t>(dx) + dirtyX),
                                  static_cast<float>(static_cast<int64_t>(dy) + dirtyY),
                                  static_cast<float>(dirtyWidth), static_cast<float>(dirtyHeight));
    }
    commands_.push_back(std::move(cmd));
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

void CanvasScene::reset() {
    // Nothing recorded before a reset can show through it, so drop it here
    // rather than replay it only to clear it: the kReset below restores the
    // SkCanvas to its base level, which undoes any save or clip those
    // commands (or earlier frames) left behind.
    commands_.clear();
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kReset;
    commands_.push_back(std::move(cmd));
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;

    state_ = defaultState();
    stateStack_.clear();
    pathBuilder_.reset();
    applyFont();
    if (resetHook_) resetHook_();
}

} // namespace bro::canvas
