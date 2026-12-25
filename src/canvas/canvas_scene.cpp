// CanvasScene: construction, the backing surface, and the recording half of
// the Canvas 2D API (rects, paths, transforms, images, pixel access, reset).
// Drawing state, paints and text are in canvas_scene_state.cpp; replay
// onto the surface is in canvas_scene_raster.cpp.

#include "canvas/canvas_scene.h"
#include "canvas/canvas_path.h"

#include <cmath>
#include <cstring>
#include <algorithm>
#include <limits>
#include <vector>

namespace bro::canvas {

namespace {

constexpr uint64_t kMaxPixels = 1ull << 28;   // about 1 GiB
bool usable(int w, int h) { return w > 0 && h > 0 && uint64_t(w) * uint64_t(h) <= kMaxPixels; }

gfx::FillRule ruleOf(const std::string& name) {
    return name == "evenodd" ? gfx::FillRule::EvenOdd : gfx::FillRule::NonZero;
}

} // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

CanvasScene::State CanvasScene::defaultState() {
    // Black fill and stroke. Everything else is State's own defaults.
    State s;
    s.strokePaint.stroke = gfx::Stroke{.miterLimit = s.miterLimitVal};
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
    dropSurface();
    adopted_.reset();
    adoptedUpload_.reset();
    snapshotImage_.reset();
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

void CanvasScene::dropSurface() {
    surface_.reset();
    shown_.reset();
    canvas_.reset();
    list_.clear();
    surfWidth_ = surfHeight_ = 0;
    clipped_ = false;
    forgetKept(true);
}

void CanvasScene::ensureSurface(int w, int h, bool forceRaster, bool checkOrphaned) {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (!usable(w, h)) {
        dropSurface();
        return;
    }
    if (surface_ && surfWidth_ == w && surfHeight_ == h) return;

    dropSurface();
    surfWidth_ = w;
    surfHeight_ = h;
    const bool useRaster = !gpu() || preferRaster_ || forceRaster || (checkOrphaned && isOrphaned());
    gpuRefused_ = false;
    if (!useRaster) surface_ = render::LayerSurface::make(gpu(), w, h, format_.wide);
    // Refused on the GPU (past the device's image size: a 23232 px wide strip
    // of a mix on a 16384 px Apple GPU): the canvas draws in memory instead,
    // as a browser's oversize canvas does, rather than drawing nothing.
    if (!useRaster && !surface_) gpuRefused_ = true;
    if (!surface_) surface_ = render::LayerSurface::make(nullptr, w, h, format_.wide);
    if (surface_ && opaque_) backWithBlack();
    changed();
}

bool CanvasScene::prepareCanvas(bool forceRaster, bool checkOrphaned) {
    ensureSurface(queryLayoutWidth(), queryLayoutHeight(), forceRaster, checkOrphaned);
    if (!surface_) return false;
    if (!canvas_) {
        canvas_ = std::make_unique<gfx::Canvas>(list_, surfWidth_, surfHeight_, format_);
        // The drawing state's clip and transform live one save level above the
        // canvas's base, so that kReset can drop a clip() made outside any
        // save() by restoring to the base and opening the level again: there is
        // no other way to take a clip back.
        canvas_->save();
    }
    return true;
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
    changed();
}

// ---------------------------------------------------------------------------
// Path API
// ---------------------------------------------------------------------------

void CanvasScene::beginPath() {
    path_.clear();
}

void CanvasScene::moveTo(float x, float y) {
    path_.moveTo(x, y);
}

void CanvasScene::lineTo(float x, float y) {
    openedAt(path_, x, y).lineTo(x, y);
}

void CanvasScene::polyline(const float* coords, int numPoints) {
    if (!coords || numPoints < 1 || numPoints > (std::numeric_limits<int>::max() / 2)) return;
    path_.moveTo(coords[0], coords[1]);
    for (int i = 1; i < numPoints; ++i) {
        const size_t idx = static_cast<size_t>(i) * 2;
        path_.lineTo(coords[idx], coords[idx + 1]);
    }
}

void CanvasScene::closePath() {
    path_.close();
}

void CanvasScene::stroke() {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kStrokePath;
    cmd.paint = makeStrokePaint();
    cmd.path = path_;
    recordDraw(std::move(cmd));
}

void CanvasScene::stroke(const gfx::Path& path) {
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
    cmd.path = path_;
    cmd.path.rule = ruleOf(fillRule);
    recordDraw(std::move(cmd));
}

void CanvasScene::fill(const gfx::Path& path, const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kFillPath;
    cmd.paint = makeFillPaint();
    cmd.path = path;
    cmd.path.rule = ruleOf(fillRule);
    recordDraw(std::move(cmd));
}

void CanvasScene::clip(const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kClipPath;
    cmd.path = path_;
    cmd.path.rule = ruleOf(fillRule);
    commands_.push_back(std::move(cmd));
}

void CanvasScene::clip(const gfx::Path& path, const std::string& fillRule) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kClipPath;
    cmd.path = path;
    cmd.path.rule = ruleOf(fillRule);
    commands_.push_back(std::move(cmd));
}

void CanvasScene::arc(float cx, float cy, float radius, float startAngle, float endAngle, bool acw) {
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(radius) ||
        !std::isfinite(startAngle) || !std::isfinite(endAngle)) return;
    addArc(path_, cx, cy, radius, startAngle, endAngle, acw);
}

void CanvasScene::arcTo(float x1, float y1, float x2, float y2, float radius) {
    openedAt(path_, x1, y1).arcTo({x1, y1}, {x2, y2}, radius);
}

void CanvasScene::bezierCurveTo(float cp1x, float cp1y, float cp2x, float cp2y, float x, float y) {
    openedAt(path_, cp1x, cp1y).cubicTo({cp1x, cp1y}, {cp2x, cp2y}, {x, y});
}

void CanvasScene::quadraticCurveTo(float cpx, float cpy, float x, float y) {
    openedAt(path_, cpx, cpy).quadTo({cpx, cpy}, {x, y});
}

void CanvasScene::ellipse(float cx, float cy, float rx, float ry, float rotation,
                          float startAngle, float endAngle, bool acw) {
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(rx) || !std::isfinite(ry) ||
        !std::isfinite(rotation) || !std::isfinite(startAngle) || !std::isfinite(endAngle)) return;
    addEllipse(path_, cx, cy, rx, ry, rotation, startAngle, endAngle, acw);
}

void CanvasScene::rect(float x, float y, float w, float h) {
    path_.addRect(gfx::Rect::xywh(x, y, w, h));
}

void CanvasScene::roundRect(float x, float y, float w, float h, const gfx::Point (&radii)[4]) {
    path_.addRRect(gfx::RRect::make(gfx::Rect::xywh(x, y, w, h).sorted(), radii));
}

// Expects (x, y) already mapped into path space by the caller (host_canvas2d.cpp
// applies the inverse CTM before calling here).
bool CanvasScene::isPointInPath(float x, float y, const std::string& fillRule) {
    return isPointInPath(path_, x, y, fillRule);
}

bool CanvasScene::isPointInPath(const gfx::Path& path, float x, float y, const std::string& fillRule) {
    gfx::Path p = path;
    p.rule = ruleOf(fillRule);
    return p.contains({x, y});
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
    cmd.p[0] = angle;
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
    if (!rgbaData || !usable(imgW, imgH)) return;
    drawImage(gfx::Image::copy(static_cast<const uint8_t*>(rgbaData), imgW, imgH, static_cast<size_t>(imgW) * 4, false),
              sx, sy, sw, sh, dx, dy, dw, dh);
}

// ---------------------------------------------------------------------------
// Pixel manipulation
// ---------------------------------------------------------------------------

std::vector<uint8_t> CanvasScene::getImageData(int x, int y, int w, int h) {
    if (!usable(w, h)) return {};
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
    constexpr int kFar = 1 << 30;
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (opaque_ && !adopted_) prepareCanvas();   // black where nothing was drawn
    if (x > -kFar && x < kFar && y > -kFar && y < kFar) readCanvas(gfx::IRect::xywh(x, y, w, h), false, pixels.data());
    return pixels;
}

bool CanvasScene::readCanvas(const gfx::IRect& r, bool premultiplied, uint8_t* rgba) const {
    if (!adopted_ && !surface_) return false;
    if (!(adopted_ ? adopted_->format() : format_).plain()) return readBytes(r, premultiplied, rgba);
    const int w = adopted_ ? adopted_->width() : surface_.width(), h = adopted_ ? adopted_->height() : surface_.height();
    const gfx::IRect in = r.intersect({0, 0, w, h});
    if (in.empty()) return true;
    const size_t stride = static_cast<size_t>(r.width()) * 4, row = static_cast<size_t>(in.width()) * 4;
    uint8_t* const to = rgba + static_cast<size_t>(in.top - r.top) * stride + static_cast<size_t>(in.left - r.left) * 4;

    const uint8_t* from = nullptr;   // the first pixel of `in`
    size_t fromStride = static_cast<size_t>(w) * 4;
    bool fromPremultiplied = true;
    if (adopted_ && adopted_->pixels()) {
        from = adopted_->pixels();
        fromPremultiplied = adopted_->premultiplied();
    } else if (!adopted_ && surface_.bitmap) {
        from = surface_.bitmap->data();
    } else {
        const gfx::TextureRef& texture = adopted_ ? adopted_->texture() : surface_.texture;
        if (!texture || !gpu() || !gpu()->read(*texture, in, to, stride)) return false;
    }
    if (from) from += static_cast<size_t>(in.top) * fromStride + static_cast<size_t>(in.left) * 4;
    for (int y = 0; y < in.height(); ++y) {
        uint8_t* const t = to + static_cast<size_t>(y) * stride;
        const uint8_t* const f = from ? from + static_cast<size_t>(y) * fromStride : t;
        if (premultiplied && !fromPremultiplied) gfx::premultiply(f, t, static_cast<size_t>(in.width()));
        else if (!premultiplied && fromPremultiplied) gfx::unpremultiply(f, t, static_cast<size_t>(in.width()));
        else if (f != t) std::memcpy(t, f, row);
    }
    return true;
}

gfx::ImageRef CanvasScene::displayImage() const {
    if (adopted_) return adopted_;
    if (surface_.texture) return gfx::Image::of(surface_.texture, surfWidth_, surfHeight_, format_);
    const render::BitmapRef& b = surface_.bitmap;
    if (b && b->wide()) return gfx::Image::wide(b->halves().rgba, b->width(), b->height(), format_.space, b);
    return b ? gfx::Image::wrap(b->data(), b->width(), b->height(), true, b, 0, format_.space) : nullptr;
}

void CanvasScene::drawImage(gfx::ImageRef img,
                            float sx, float sy, float sw, float sh,
                            float dx, float dy, float dw, float dh,
                            gfx::PreloadRef upload) {
    if (!img) return;
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kDrawImage;
    cmd.paint = makeImagePaint();
    cmd.img = std::move(img);
    cmd.src = gfx::Rect::xywh(sx, sy, sw, sh);
    cmd.dst = gfx::Rect::xywh(dx, dy, dw, dh);
    cmd.samp = imageSampling();
    if (gpu()) cmd.upload = std::move(upload);
    recordDraw(std::move(cmd));
}

void CanvasScene::drawVector(std::function<void(gfx::Canvas&)> draw) {
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kDrawVector;
    cmd.paint = makeImagePaint();
    cmd.vector = std::make_shared<const std::function<void(gfx::Canvas&)>>(std::move(draw));
    recordDraw(std::move(cmd));
}

void CanvasScene::putImage(gfx::ImageRef img, gfx::PreloadRef upload) {
    if (!img) return;
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kAdoptImage;
    cmd.img = std::move(img);
    if (gpu()) cmd.upload = std::move(upload);
    commands_.push_back(std::move(cmd));
    changed();
}

gfx::ImageRef CanvasScene::snapshotImage() {
    if (snapshotImage_ && commands_.empty()) return snapshotImage_;
    // An undrawn canvas gets its (transparent) surface made to copy.
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (adopted_) return snapshotImage_ = adopted_;
    if (!prepareCanvas()) return nullptr;
    if (surface_.isGpu()) {
        snapshotImage_ = gfx::Image::of(gpu()->copy(*surface_.texture, {0, 0, surfWidth_, surfHeight_}), surfWidth_, surfHeight_, format_);
    } else if (const render::Bitmap& b = *surface_.bitmap; b.wide()) {
        auto own = std::make_shared<render::Bitmap>(b.width(), b.height(), true);
        std::memcpy(own->data(), b.data(), b.bytes());
        snapshotImage_ = gfx::Image::wide(own->halves().rgba, b.width(), b.height(), format_.space, own);
    } else {
        snapshotImage_ = gfx::Image::copy(b.data(), b.width(), b.height(), b.stride(), true, format_.space);
    }
    return snapshotImage_;
}

const uint8_t* CanvasScene::snapshotPixels(int w, int h) {
    if (isOrphaned()) preferRaster_ = true;
    if (snapshotValid_ && snapshotW_ == w && snapshotH_ == h && !snapshot_.empty()) return snapshot_.data();
    snapshotValid_ = false;
    if (!usable(w, h)) return nullptr;

    // A canvas nothing has drawn to yet has no surface
    // (flushCommands creates it only for a command); its bitmap is still
    // transparent black of its size, so make the surface to read that from.
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (!adopted_) prepareCanvas();
    snapshot_.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
    if (!readCanvas({0, 0, w, h}, false, snapshot_.data())) {
        snapshot_.clear();
        return nullptr;
    }
    snapshotW_ = w;
    snapshotH_ = h;
    snapshotValid_ = true;
    return snapshot_.data();
}

const uint8_t* CanvasScene::snapshotPremulPixels(int w, int h) {
    if (isOrphaned()) preferRaster_ = true;
    if (!usable(w, h)) {
        snapshotPremulValid_ = false;
        return nullptr;
    }
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (!adopted_) prepareCanvas();
    if (!adopted_ && format_.plain() && surface_.bitmap && surface_.width() == w && surface_.height() == h) return surface_.bitmap->data();
    if (snapshotPremulValid_ && snapshotPremulW_ == w && snapshotPremulH_ == h && !snapshotPremul_.empty()) {
        return snapshotPremul_.data();
    }
    snapshotPremulValid_ = false;
    snapshotPremul_.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
    if (!readCanvas({0, 0, w, h}, true, snapshotPremul_.data())) {
        snapshotPremul_.clear();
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
    if (!data || !usable(w, h)) return;
    if (!format_.plain()) {
        std::vector<float> all(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        for (size_t k = 0; k < all.size(); ++k) all[k] = static_cast<float>(data[k]) / 255.0f;
        putPixels(all.data(), gfx::Space::Srgb, w, h, dx, dy, dirtyX, dirtyY, dirtyWidth, dirtyHeight);
        return;
    }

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

    // Only the dirty part, multiplied by alpha as the bitmap is.
    const size_t row = static_cast<size_t>(dirtyWidth) * 4;
    auto own = std::make_shared_for_overwrite<uint8_t[]>(row * static_cast<size_t>(dirtyHeight));
    for (int y = 0; y < dirtyHeight; ++y) {
        const size_t from = (static_cast<size_t>(dirtyY + y) * static_cast<size_t>(w) + static_cast<size_t>(dirtyX)) * 4;
        gfx::premultiply(data + from, own.get() + row * static_cast<size_t>(y), static_cast<size_t>(dirtyWidth));
    }
    if (opaque_)   // over black
        for (size_t k = 3; k < row * static_cast<size_t>(dirtyHeight); k += 4) own[static_cast<std::ptrdiff_t>(k)] = 255;
    const uint8_t* const rgba = own.get();

    CanvasCmd cmd;
    cmd.type = CanvasCmd::kPutImageData;
    cmd.img = gfx::Image::wrap(rgba, dirtyWidth, dirtyHeight, true, std::move(own));
    cmd.p[0] = static_cast<float>(static_cast<int64_t>(dx) + dirtyX);
    cmd.p[1] = static_cast<float>(static_cast<int64_t>(dy) + dirtyY);
    commands_.push_back(std::move(cmd));
    changed();
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

void CanvasScene::reset() {
    // Nothing recorded before a reset can show through it, so drop it here
    // rather than replay it only to clear it: the kReset below restores the
    // canvas to its base level, which undoes any save or clip those
    // commands (or earlier frames) left behind.
    commands_.clear();
    CanvasCmd cmd;
    cmd.type = CanvasCmd::kReset;
    commands_.push_back(std::move(cmd));
    changed();

    state_ = defaultState();
    stateStack_.clear();
    path_.clear();
    applyFont();
    if (resetHook_) resetHook_();
}

} // namespace bro::canvas
