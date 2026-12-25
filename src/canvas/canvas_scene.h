#pragma once

#include "canvas/canvas2d.h"
#include "render/font_fallback.h"
#include "render/renderer.h"
#include "render/shaped_run.h"
#include "render/surface.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace bro::canvas {

/// Deferred canvas command — recorded during JS, replayed during rasterize().
struct CanvasCmd {
    enum Type : uint8_t {
        kFillRect, kStrokeRect, kClearRect,
        kStrokePath, kFillPath, kClipPath,
        kFillText, kStrokeText,
        kDrawImage, kPutImageData,
        kSave, kRestore,
        kTranslate, kRotate, kScale,
        kSetTransform, kResetTransform, kConcatTransform,
        kReset,
        // The whole bitmap becomes `img` (putImage): adopted rather than
        // drawn when nothing else follows a reset (see adoptImage).
        kAdoptImage,
        kDrawVector   // `vector` draws it
    };
    Type type;
    gfx::Paint paint;
    gfx::Path path;
    float p[6] = {};
    // Text commands carry an already-shaped blob. Shaping happens on the JS
    // thread when the command is recorded, against the scene's own shaper, so
    // the canvas worker replays glyphs and never touches a shaping cache that
    // belongs to another thread.
    render::TextBlobRef blob;
    // What the blob was shaped from, and its clusters, where the glyphs alone
    // do not say it (see drawing()).
    std::string text;
    std::vector<render::ShapedRun::ClusterInfo> clusters;
    gfx::ImageRef img;
    gfx::Rect src{}, dst{};
    gfx::Sampling samp;
    // ctx.filter, resolved to an immutable filter on the JS thread when
    // the draw was recorded. Non-null means the replay draws this command into
    // a layer that the filter is applied to on restore.
    gfx::FilterRef filter;
    // The canvas shadow, as a shadow-only filter (offset, blur, colour,
    // and `filter` as its input, since the spec shadows the filtered image).
    // Non-null means the replay first draws the command into a layer this
    // filter turns into just the shadow, composited on its own, and then
    // draws the command itself.
    gfx::FilterRef shadow;
    // Set when `filter` or `shadow` is: globalAlpha and the composite
    // operation then ride here rather than on `paint`, because the spec
    // applies them after the filter, and separately to the shadow and to the
    // shape.
    float layerAlpha = 1.0f;
    gfx::Blend layerBlend = gfx::Blend::SrcOver;
    // An image command whose picture is on its way to the GPU ahead of its first
    // draw (an ImageBitmap, a big <img>).
    gfx::PreloadRef upload;
    std::shared_ptr<const std::function<void(gfx::Canvas&)>> vector;
};

/// The state behind a CanvasPattern: an immutable image snapshot, the
/// repetition as a pair of tile modes (None for a non-repeating axis), and
/// the pattern transform. Shared between the JS CanvasPattern object and every
/// canvas state whose fill/stroke style names it, because setTransform() after
/// assignment must reach the next draw. Only ever read and written on the JS
/// thread: the shader is built when a draw is recorded, and replay sees
/// only that shader.
struct CanvasPatternData {
    gfx::ImageRef image;
    gfx::Tile tileX = gfx::Tile::Repeat;
    gfx::Tile tileY = gfx::Tile::Repeat;
    gfx::Matrix transform;
};

/// Canvas2D TextMetrics. Every distance is measured from the *alignment point*
/// — the (x, y) that would be passed to fillText — which is why textAlign and
/// textBaseline change these numbers even though they do not change the glyphs.
/// Positive means right of, or above, that point.
struct CanvasTextMetrics {
    float width = 0.0f;
    // Ink extents, horizontally. `left` is positive when ink reaches left of
    // the alignment point (an italic overhang, or any centred/right-aligned
    // text).
    float actualLeft = 0.0f;
    float actualRight = 0.0f;
    // Ink extents, vertically — the tight bounding box of the glyphs actually
    // drawn, so "abc" and "ABC" report different ascents.
    float actualAscent = 0.0f;
    float actualDescent = 0.0f;
    // The font's own line box, independent of which glyphs were asked for.
    float fontAscent = 0.0f;
    float fontDescent = 0.0f;
    // The em square.
    float emAscent = 0.0f;
    float emDescent = 0.0f;
    // Where the named baselines sit relative to the alignment point.
    float hangingBaseline = 0.0f;
    float alphabeticBaseline = 0.0f;
    float ideographicBaseline = 0.0f;
};

/// A canvas's 2D context and its bitmap: on its renderer's GPU when it has one,
/// else in memory. Draw operations are recorded into a command buffer during JS
/// execution and replayed onto the bitmap during rasterize(), keeping the cost
/// of drawing out of the JS phase. The engine composites the surface: its
/// texture in place, or its pixels.
class CanvasScene {
public:
    explicit CanvasScene(render::Renderer* renderer);
    ~CanvasScene();

    CanvasScene(const CanvasScene&) = delete;
    CanvasScene& operator=(const CanvasScene&) = delete;

    /// Process-unique, never-recycled id. Composited UILayers and recorded
    /// Cmd_LayerBreak commands name this scene by id and resolve it through
    /// the engine's registry at use time, so a layer recorded before the
    /// scene was destroyed resolves to null instead of dangling — no
    /// pointer-scrubbing pass over the layer buffers required.
    uint64_t sceneId() const { return sceneId_; }

    // --- Layout / lifecycle callbacks (unchanged) ---

    using LayoutCallback = void(*)(void* userdata, float& outX, float& outY, float& outW, float& outH);
    void setLayoutCallback(LayoutCallback cb, void* ud) { layoutCb_ = cb; layoutUd_ = ud; }

    using DetachedCallback = bool(*)(void* userdata);
    void setDetachedCallback(DetachedCallback cb, void* ud) { detachedCb_ = cb; detachedUd_ = ud; }

    // Liveness predicate for the backing Element. The detached/layout
    // callbacks above hold a raw dom::Element* as their userdata; that Element
    // can be freed (deferred-free / pointer reuse) while this scene survives.
    // This predicate answers "is the Element pointer still alive?" via a
    // pointer-value lookup that never dereferences it (Document::isNodeLive),
    // so the per-frame callbacks can be gated on it instead of trusting the
    // raw pointer. liveUd_ is the owning Document.
    using LiveCheckCallback = bool(*)(void* doc, void* node);
    void setLiveCheck(LiveCheckCallback cb, void* doc) { liveCb_ = cb; liveUd_ = doc; }

    void cleanup();

    render::Renderer* renderer() const { return renderer_; }
    int width() const { return queryLayoutWidth(); }
    int height() const { return queryLayoutHeight(); }
    /// The canvas's bitmap, or an adopted image drawn at the size it shows at;
    /// ready to sample after rasterize(). Empty before anything was drawn.
    /// Of a canvas in another format than sRGB's 8 bits, on the GPU, a copy in that.
    const render::LayerSurface& surface() const { return shown_ ? shown_ : surface_; }

    /// getContext('2d', {colorSpace, colorType}): the space its colours are
    /// mixed in and what its pixels are. Anything drawn before is gone.
    /// `extended`: its toneMapping lets what is brighter than white be so.
    void setFormat(gfx::PixelFormat format, bool extended = false);
    gfx::PixelFormat format() const { return format_; }
    bool extendedRange() const { return extended_; }

    /// Set the canvas's intrinsic bitmap size (HTML canvas.width/height).
    /// When non-zero, takes precedence over layout-derived size — the surface
    /// resizes the moment the JS attribute is set, without waiting for the
    /// next layout pass to publish a new content rect. Pass 0 to clear back to
    /// layout-driven sizing. Atomic so the raster thread reads consistently.
    void setIntrinsicSize(int w, int h) {
        intrinsicW_.store(w, std::memory_order_relaxed);
        intrinsicH_.store(h, std::memory_order_relaxed);
    }
    /// getContext('2d', {alpha: false}): the bitmap starts black, and nothing
    /// drawn, cleared or put leaves any of it less than opaque.
    void setOpaque();
    void setIntrinsicWidth(int w)  { intrinsicW_.store(w, std::memory_order_relaxed); }
    void setIntrinsicHeight(int h) { intrinsicH_.store(h, std::memory_order_relaxed); }
    void ensureSurface(int w, int h, bool forceRaster = false, bool checkOrphaned = true);

    void setViewportScroll(float scrollY) { viewportScrollY_ = scrollY; }
    /// The backing element is gone (destroyed, or its wrapper finalized): the
    /// engine reclaims the scene. An element merely out of the document is
    /// not gone: it may be put back (a virtual list's recycled cell), and its
    /// bitmap and context go with it, as in a browser.
    bool elementGone() const { return gone_; }

    // --- Canvas 2D state setters (called from JS bindings) ---

    // A gfx::Color may lie outside sRGB (numbers beyond 0..1): only for a
    // canvas whose format() is not plain.
    void setFillColor(const gfx::Color& c);
    void setFillColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { setFillColor(gfx::Color::rgba8(r, g, b, a)); }
    void getFillColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const;

    void setStrokeColor(const gfx::Color& c);
    void setStrokeColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { setStrokeColor(gfx::Color::rgba8(r, g, b, a)); }
    void getStrokeColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const;

    // Gradient / pattern shaders. Pass nullptr to clear back to solid color.
    // Setting a solid color via setFillColor/setStrokeColor also clears
    // any shader (matches the Canvas 2D spec — fillStyle = "red" replaces
    // the previous gradient).
    void setFillShader(gfx::ShaderRef shader);
    void setStrokeShader(gfx::ShaderRef shader);

    // CanvasPattern styles. The shader is built per draw from the pattern's
    // current transform and the current image-smoothing state, so neither is
    // frozen at assignment time. Setting a color or a gradient clears it.
    void setFillPattern(std::shared_ptr<CanvasPatternData> pattern);
    void setStrokePattern(std::shared_ptr<CanvasPatternData> pattern);
    bool hasFillShader() const   { return static_cast<bool>(state_.fillPaint.shader); }
    bool hasStrokeShader() const { return static_cast<bool>(state_.strokePaint.shader); }

    void setLineWidth(float w);
    float lineWidth() const;

    void setGlobalAlpha(float a);
    float globalAlpha() const;

    void setLineCap(int cap);     // 0=butt, 1=round, 2=square
    int lineCap() const;
    void setLineJoin(int join);   // 0=miter, 1=round, 2=bevel
    int lineJoin() const;
    void setMiterLimit(float limit);
    float miterLimit() const;

    void setGlobalCompositeOperation(int op);
    int globalCompositeOperation() const;

    void setFont(const std::string& fontStr);
    const std::string& fontString() const { return state_.fontStr; }

    // 0=start, 1=center, 2=right, 3=end, 4=left. `start`/`end` are
    // direction-relative and resolve against direction(); `left`/`right` are
    // absolute. They are distinct codes because the getter has to round-trip
    // what was assigned.
    void setTextAlign(int align);
    int textAlign() const { return state_.textAlignVal; }
    void setTextBaseline(int bl);   // 0=alphabetic, 1=top, 2=middle, 3=bottom, 4=hanging, 5=ideographic
    int textBaseline() const { return state_.textBaselineVal; }

    // Canvas2D `direction`: 0=ltr, 1=rtl, 2=inherit. This is the base
    // direction text is shaped against and what `start`/`end` alignment mean.
    void setDirection(int dir);
    int direction() const { return state_.directionVal; }

    // Canvas2D `letterSpacing` and `wordSpacing`: a CSS length, read back as
    // written; anything else is ignored. `fontKerning`: auto, normal or none.
    void setLetterSpacing(const std::string& length) { setSpacing(state_.letterSpacingStr, length); }
    void setWordSpacing(const std::string& length) { setSpacing(state_.wordSpacingStr, length); }
    const std::string& letterSpacing() const { return state_.letterSpacingStr; }
    const std::string& wordSpacing() const { return state_.wordSpacingStr; }
    void setFontKerning(const std::string& v) { if (v == "auto" || v == "normal" || v == "none") state_.fontKerning = v; }
    const std::string& fontKerning() const { return state_.fontKerning; }
    // `textRendering`: auto, optimizeSpeed, optimizeLegibility, or
    // geometricPrecision, which measures and draws unhinted, as SVG text is.
    void setTextRendering(const std::string& v);
    const std::string& textRendering() const { return state_.textRendering; }

    // Shadows. Negative or non-finite blur and non-finite offsets are
    // ignored, as the spec says for these attributes. A shadow is drawn only
    // while the colour is not fully transparent and the blur or an offset is
    // non-zero; the offsets are canvas pixels, unaffected by the transform,
    // and the blur is a Gaussian of sigma shadowBlur / 2.
    void setShadowBlur(float blur);
    float shadowBlur() const { return state_.shadowBlurVal; }
    void setShadowColor(const gfx::Color& c) { state_.shadowColor = c; }
    void setShadowColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { setShadowColor(gfx::Color::rgba8(r, g, b, a)); }
    void getShadowColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const;
    void setShadowOffsetX(float x);
    float shadowOffsetX() const { return state_.shadowOX; }
    void setShadowOffsetY(float y);
    float shadowOffsetY() const { return state_.shadowOY; }

    void setImageSmoothingEnabled(bool v);
    bool imageSmoothingEnabled() const { return state_.imgSmooth; }
    // 0=low, 1=medium, 2=high.
    void setImageSmoothingQuality(int q);
    int imageSmoothingQuality() const { return state_.smoothQuality; }

    // ctx.filter: a CSS <filter-value-list> or "none". Answers false and keeps
    // the current filter when the string does not parse, which is what the
    // spec says an invalid assignment does. `currentColor` is what a
    // drop-shadow() with no colour (or `currentcolor`) paints in, fixed at the
    // time of the assignment. `lengths` carries the root font size and the
    // viewport; the em size is this context's own font, also as of now.
    /// `referenced` answers the SVG filter a url(#id) names, of what the
    /// functions before it make, or that itself when there is none.
    using ReferencedFilter = std::function<gfx::FilterRef(const std::string& id, gfx::FilterRef source)>;
    bool setFilter(const std::string& filter, FilterColor currentColor = {},
                   FilterLengthContext lengths = {}, const ReferencedFilter& referenced = {});
    const std::string& filterString() const { return state_.filterStr; }

    void setLineDash(const std::vector<float>& segments);
    const std::vector<float>& lineDash() const;
    void setLineDashOffset(float off);
    float lineDashOffset() const;

    // --- Drawing methods ---

    void fillRect(float x, float y, float w, float h);
    void strokeRect(float x, float y, float w, float h);
    void clearRect(float x, float y, float w, float h);
    void fillText(const std::string& text, float x, float y, float maxWidth = -1.0f);
    void strokeText(const std::string& text, float x, float y, float maxWidth = -1.0f);
    CanvasTextMetrics measureText(const std::string& text);

    // --- Path API ---

    void beginPath();
    void moveTo(float x, float y);
    void lineTo(float x, float y);
    void polyline(const float* coords, int numPoints);  // batch [x0,y0,x1,y1,...]
    void closePath();
    void stroke();
    void stroke(const gfx::Path& path);
    void fill(const std::string& fillRule = "nonzero");
    void fill(const gfx::Path& path, const std::string& fillRule = "nonzero");
    void clip(const std::string& fillRule = "nonzero");
    void clip(const gfx::Path& path, const std::string& fillRule = "nonzero");
    void arc(float cx, float cy, float radius, float startAngle, float endAngle, bool acw);
    void arcTo(float x1, float y1, float x2, float y2, float radius);
    void bezierCurveTo(float cp1x, float cp1y, float cp2x, float cp2y, float x, float y);
    void quadraticCurveTo(float cpx, float cpy, float x, float y);
    void ellipse(float cx, float cy, float rx, float ry, float rotation,
                 float startAngle, float endAngle, bool acw);
    void rect(float x, float y, float w, float h);
    void roundRect(float x, float y, float w, float h, const gfx::Point (&radii)[4]);
    bool isPointInPath(float x, float y, const std::string& fillRule = "nonzero");
    bool isPointInPath(const gfx::Path& path, float x, float y, const std::string& fillRule = "nonzero");

    // --- Transform ---

    void save();
    void restore();
    void translate(float tx, float ty);
    void rotate(float angle);
    void scale(float sx, float sy);
    void setTransform(float a, float b, float c, float d, float e, float f);
    void resetTransform();
    void transform(float a, float b, float c, float d, float e, float f);

    // --- Image ---

    void drawImage(const void* rgbaData, int imgW, int imgH,
                   float sx, float sy, float sw, float sh,
                   float dx, float dy, float dw, float dh);

    /// The same of a picture that is there already, often one shared across
    /// many blits (the snapshot of a sprite atlas), with no copy of its pixels.
    /// `upload`, when given, is it on its way to the GPU: a frame that would
    /// wait for that shows the canvas as it was (rasterize's mayDefer).
    void drawImage(gfx::ImageRef img,
                   float sx, float sy, float sw, float sh,
                   float dx, float dy, float dw, float dh,
                   gfx::PreloadRef upload = nullptr);

    /// What `draw` draws, as one picture under this context's transform, clip,
    /// globalAlpha, composite operation, filter and shadow. It is called when
    /// the commands are replayed, on whichever thread does that, once or more:
    /// it holds what it needs, and that does not change.
    void drawVector(std::function<void(gfx::Canvas&)> draw);

    /// The whole bitmap becomes `img` (w x h, the canvas's size), as
    /// putImageData at (0, 0) would make it, without reading its pixels on
    /// this thread: an ImageBitmap shown through a bitmaprenderer context.
    /// After a reset with nothing else drawn, the canvas adopts the image (its
    /// texture, with `upload`) instead of making a surface and copying it in:
    /// the compositor, the readbacks and drawImage(canvas) read it as it is.
    void putImage(gfx::ImageRef img, gfx::PreloadRef upload);

    /// What the canvas shows, as an image: the adopted one (putImage), else
    /// the surface itself, not a copy: good until the canvas is drawn on again.
    /// Null with neither.
    gfx::ImageRef displayImage() const;

    // --- Pixel manipulation ---

    std::vector<uint8_t> getImageData(int x, int y, int w, int h);
    void putImageData(const uint8_t* data, int w, int h, int dx, int dy);
    void putImageData(const uint8_t* data, int w, int h, int dx, int dy,
                      int dirtyX, int dirtyY, int dirtyWidth, int dirtyHeight);

    /// The two again in floats not multiplied by alpha, in the space `to` or
    /// `from`: with a canvas of any format, all it holds. Empty when too large.
    std::vector<float> getPixels(int x, int y, int w, int h, gfx::Space to);
    void putPixels(const float* data, gfx::Space from, int w, int h, int dx, int dy,
                   int dirtyX, int dirtyY, int dirtyWidth, int dirtyHeight);

    /// Cached pixel snapshot of the surface's (0,0,w,h) region, suitable for
    /// drawImage(<canvas>) sources. Returns a pointer into a buffer owned by
    /// this scene; the pointer is valid until the next mutation (any new draw
    /// command, reset, or surface resize) or scene destruction. Returns
    /// nullptr only if `surface_` cannot be created (e.g. zero-sized canvas).
    ///
    /// Re-reads from the surface only when the cache is stale. Lets a scene
    /// be used as a sprite atlas without paying a GPU readback per blit.
    const uint8_t* snapshotPixels(int w, int h);
    /// The same with its colours multiplied by alpha; no copy when the surface
    /// is in memory.
    const uint8_t* snapshotPremulPixels(int w, int h);

    /// A copy of the canvas as it is now, for drawImage(<canvas>) and patterns:
    /// on the GPU when the canvas is. The same image until something is drawn,
    /// the surface resizes or reset() runs. Null when there is no surface.
    gfx::ImageRef snapshotImage();

    /// The canvas as the commands that make it, from transparent on: what a PDF
    /// has instead of its pixels. Null when they are not known: parts of it
    /// were erased or put as pixels, or there were too many. flush() first.
    struct Drawing {
        int width = 0, height = 0;
        std::vector<CanvasCmd> commands;
    };
    std::optional<Drawing> drawing();

    // --- Reset ---

    /// ctx.reset(), and what setting canvas.width/height does: clear the
    /// bitmap to transparent black, empty the current path and the state
    /// stack, and put the transform, clip, line dash and every attribute back
    /// to its default.
    void reset();

    /// Called at the end of every reset(). The JS binding keeps a little
    /// drawing state of its own (the transform it answers getTransform()
    /// from, a gradient or pattern style object), and this is how a reset
    /// that did not come through ctx.reset() — a canvas.width assignment —
    /// reaches it. JS thread only.
    void setResetHook(std::function<void()> hook) { resetHook_ = std::move(hook); }

    // --- Compositing support ---

    /// Bring the backing surface to the layout size and replay the frame's
    /// commands onto it. Call once per frame before compositing.
    ///
    /// `mayDefer` (a windowed frame, a headless step's flush): when a command
    /// draws a texture whose upload is not in yet (an ImageBitmap drawn in the
    /// frame it arrived: its staging copy being written, or its copy still
    /// crossing the bus on the copy queue), the replay waits for a later frame
    /// instead of stalling this one — the canvas keeps showing what it showed
    /// and the upload's submission wakes the loop. Bounded: after
    /// kMaxUploadDeferMs of holding back the replay waits. Readbacks
    /// (getImageData, snapshots) and headless captures never defer.
    void rasterize(bool mayDefer = false);
    static constexpr double kMaxUploadDeferMs = 500.0;

    void getScreenRect(float& x, float& y, float& w, float& h) const {
        x = screenX_; y = screenY_;
        w = static_cast<float>(surfWidth_);
        h = static_cast<float>(surfHeight_);
    }

    /// Flush any pending deferred commands onto the surface.
    /// Used by the main-thread system-panel layer-break callback (headless),
    /// which draws this surface straight onto the enclosing panel's. Safe no-op if there are no pending commands.
    void flush() { flushCommands(); }

    /// Main thread: move recorded commands into the staged buffer so the
    /// engine's raster thread can replay them via flushStaged() (system panels,
    /// iframes) without racing on commands_ while JS is still running. Must
    /// only be called when the raster thread is idle.
    void stageCommandsForRaster();

    /// Raster thread: replay staged commands onto the surface.
    /// Counterpart to stageCommandsForRaster(). Safe no-op if nothing staged.
    void flushStaged() { flushStagedCommands(); }

    /// Mark the canvas as dirty (needing re-rasterization).
    void markDirty() { dirty_ = true; }
    bool isDirty() const { return dirty_; }
    /// Changes whenever rasterize() changed what the compositor samples.
    uint64_t contentGeneration() const { return contentGeneration_; }
    void clearDirty() { dirty_ = false; }
    /// The per-frame check: is the backing element still alive? The Element
    /// behind detachedUd_ may have been freed out from under us
    /// (deferred-free / pointer reuse); then the scene is finalized instead of
    /// dereferencing a dead pointer. Out of the document is not dead: a
    /// canvas removed and put back (or never put in: a sprite atlas, a
    /// readback target) keeps its scene until its element goes.
    void checkElement() {
        if (detachedCb_ && !backingElementAlive()) onElementFinalized();
    }

    /// Called from the JS HTMLCanvasElement finalizer when its wrapper is
    /// GC'd, and from ~Element. The element it pointed at is about to be
    /// freed, so we drop the callback userdata that aimed at it and mark the
    /// scene gone — the engine's next per-frame cleanup pass collects it.
    void onElementFinalized() {
        gone_ = true;
        detachedCb_ = nullptr;
        detachedUd_ = nullptr;
        layoutCb_ = nullptr;
        layoutUd_ = nullptr;
    }

    /// Trampoline suitable as dom::Element's canvas-scene on-destroy hook
    /// (Element holds the scene as an opaque void*). Invoked from ~Element.
    static void onBackingElementDestroyed(void* scene) {
        if (scene) static_cast<CanvasScene*>(scene)->onElementFinalized();
    }

    /// The Element this scene's callbacks point at (the detached/layout
    /// userdata), or null once the Element has been finalized. The engine uses
    /// this to clear the Element's back-pointer before reclaiming the scene, so
    /// a later ~Element never calls onElementFinalized() on freed memory.
    void* backingElement() const { return detachedUd_; }

    /// True if the backing Element pointer is safe to dereference — it is still
    /// a live node owned-or-pending in its Document. Returns false once the
    /// Element has been finalized (null userdata) or freed (not live). The
    /// liveness check never dereferences the pointer, so this is safe to call
    /// even if the Element was already destroyed. With no predicate set
    /// (headless tests that never wire one), falls back to the null check.
    bool backingElementAlive() const {
        if (!detachedUd_) return false;
        if (liveCb_ && !liveCb_(liveUd_, detachedUd_)) return false;
        return true;
    }

private:
    /// Replay all deferred commands onto the surface.
    void flushCommands();
    /// Replay staged commands (raster thread path).
    void flushStagedCommands();
    void replay(std::vector<CanvasCmd>& cmds, bool forceRaster, bool checkOrphaned);
    /// `cmds` is resets and putImages, a putImage last: the canvas adopts
    /// that image, drops its surface and the commands, and answers true.
    bool adoptImage(std::vector<CanvasCmd>& cmds);
    static bool adoptsImage(const std::vector<CanvasCmd>& cmds);
    /// Before commands draw on the surface again: the surface made at the
    /// canvas's size, the adopted image drawn into it unless `cmds` start
    /// with a reset, and the adoption dropped.
    void releaseAdopted(const std::vector<CanvasCmd>& cmds, bool forceRaster, bool checkOrphaned);
    /// On the GPU: surface_ becomes the adopted image drawn (mipmapped) at
    /// the size it shows at, cssW x cssH at the device scale, no larger than
    /// the image, for the compositor to sample as any canvas. Redrawn when
    /// that size changes or a new image was adopted (`fresh`).
    void showAdopted(float cssW, float cssH, bool fresh);
    /// Read `r` of the canvas (the adopted image, or the surface): what lies
    /// outside it is left as `rgba` had it. False with nothing to read.
    bool readCanvas(const gfx::IRect& r, bool premultiplied, uint8_t* rgba) const;
    /// The same in floats (as getPixels), and its bytes by way of those, which
    /// leave what lies outside transparent.
    bool readFloats(const gfx::IRect& r, gfx::Space to, float* rgba) const;
    bool readBytes(const gfx::IRect& r, bool premultiplied, uint8_t* rgba) const;
    /// Brings shown_ up to date with surface_.
    void show();

    int queryLayoutWidth() const;
    int queryLayoutHeight() const;
    /// surface_ and canvas_ at the canvas's size. False when they cannot be.
    bool prepareCanvas(bool forceRaster = false, bool checkOrphaned = true);
    void dropSurface();
    gfx::Paint makeFillPaint() const;
    gfx::Paint makeStrokePaint() const;
    // The paint for a drawImage: globalAlpha and the composite op, unless a
    // filter or a shadow moves both onto the replay layer.
    gfx::Paint makeImagePaint() const;
    // True while a draw has to be replayed through layers: a filter is set,
    // or a shadow would be drawn.
    bool drawIsLayered() const;
    bool shadowActive() const;
    // The shadow-only filter for the current shadow state, or null.
    gfx::FilterRef shadowFilter() const;
    // The alpha multiplier and blend mode a draw's own paint carries — 1 and
    // source-over while the draw is layered, since the layers apply them.
    float drawAlpha() const;
    gfx::Blend drawBlend() const;
    // imageSmoothingEnabled + imageSmoothingQuality.
    gfx::Sampling imageSampling() const;
    void applyPattern(gfx::Paint& p, const std::shared_ptr<CanvasPatternData>& pat) const;
    // Every drawing command funnels through here: stamps the current filter
    // onto the command and marks the canvas dirty.
    void recordDraw(CanvasCmd&& cmd);
    // The pixels changed: what was read back or copied of them is out of date.
    void changed();
    // One replay loop for both the inline and the worker path.
    void replayCommands(std::vector<CanvasCmd>& cmds);
    void replayOne(CanvasCmd& cmd);
    // As replayOne, in a layer of its own when the composite operation also
    // changes what lies outside the shape (source-in, copy and their like).
    void replayDraw(CanvasCmd& cmd);
    // Replay `cmd` into a layer `filter` is applied to, opened under the
    // identity matrix so the filter's lengths are canvas pixels.
    void replayThroughFilter(CanvasCmd& cmd, const gfx::FilterRef& filter);
    void drawList();
    /// Black behind all of the surface, whatever canvas_ clips to.
    void backWithBlack();
    void put(const CanvasCmd& cmd);
    void writePuts();
    /// `cmd` was replayed: it goes to kept_, or starts it anew.
    void keep(CanvasCmd&& cmd);
    void forgetKept(bool whole);
    gfx::ImageRef drawable(const gfx::ImageRef& img) const;
    void applyFont();
    float adjustTextX(float x, float textWidth) const;
    float adjustTextY(float y) const;

    static uint64_t nextSceneId() {
        static std::atomic<uint64_t> counter{0};
        return ++counter;
    }
    uint64_t sceneId_ = nextSceneId();

    render::Renderer* renderer_;
    LayoutCallback layoutCb_ = nullptr;
    void* layoutUd_ = nullptr;
    DetachedCallback detachedCb_ = nullptr;
    void* detachedUd_ = nullptr;
    LiveCheckCallback liveCb_ = nullptr;
    void* liveUd_ = nullptr;
    float viewportScrollY_ = 0;
    bool gone_ = false;

    bool isOrphaned() const;

    render::LayerSurface surface_;
    int surfWidth_ = 0, surfHeight_ = 0;
    gfx::PixelFormat format_;        // surface_'s, but while it shows adopted_
    bool extended_ = false;
    render::LayerSurface shown_;     // surface_ in 8 bits of sRGB, where it is on the GPU and not that
    // Written by canvas_, which keeps the transform, clip and saves from one
    // replay to the next, and emptied onto the surface at the end of each.
    gfx::DisplayList list_;
    std::unique_ptr<gfx::Canvas> canvas_;
    std::vector<gfx::Gpu::Write> puts_;
    // What was replayed since the canvas was last empty or painted over whole,
    // for drawing(). Not whole: some of it is not known.
    std::vector<CanvasCmd> kept_;
    bool keptWhole_ = true;
    bool clipped_ = false;      // canvas_ has a clip made outside any save
    std::unordered_set<uint64_t> keptImages_;
    uint64_t keptPixels_ = 0;   // of those
    bool preferRaster_ = false;
    bool opaque_ = false;       // see setOpaque()
    // The GPU refused a surface of this size (past the device's image limit):
    // the canvas stays in memory at it rather than asking again every frame.
    bool gpuRefused_ = false;
    // An ImageBitmap the canvas shows as it is, in place of surface_
    // (putImage, adoptImage).
    gfx::ImageRef adopted_;
    gfx::PreloadRef adoptedUpload_;   // keeps its texture
    gfx::Gpu* gpu() const { return renderer_ ? renderer_->gpu() : nullptr; }

    // Snapshot cache for drawImage(<canvas>) sources — see snapshotPixels()
    // and snapshotImage(). Invalidated whenever a new draw command lands,
    // reset() runs, or the surface resizes. Cleared lazily on next call.
    std::vector<uint8_t> snapshot_;
    int snapshotW_ = 0, snapshotH_ = 0;
    bool snapshotValid_ = false;
    std::vector<uint8_t> snapshotPremul_;
    int snapshotPremulW_ = 0, snapshotPremulH_ = 0;
    bool snapshotPremulValid_ = false;
    gfx::ImageRef snapshotImage_;

    // Intrinsic bitmap size set via canvas.width / canvas.height attribute.
    // When non-zero, overrides layout-derived sizing. Atomic because the
    // raster thread reads these from queryLayoutWidth/Height while the
    // main thread writes them from JS attribute setters.
    std::atomic<int> intrinsicW_{0};
    std::atomic<int> intrinsicH_{0};

    bool dirty_ = false;  // surface pixels changed since the compositor last took them
    uint64_t contentGeneration_ = 0;  // bumped by each rasterize() that changed the pixels
    int rasterizedW_ = 0, rasterizedH_ = 0;
    double uploadDeferSinceMs_ = 0;  // when rasterize(mayDefer) began holding back for an upload (0: not)

    // Screen-space position for compositing
    float screenX_ = 0, screenY_ = 0;

    // --- Canvas 2D state ---

    // Everything save()/restore() carries and reset() puts back. The clip and
    // the transform are the exception: they live in the recorded command
    // stream, as kSave/kRestore/kClipPath and the transform commands the
    // replay follows.
    struct State {
        gfx::Paint fillPaint;
        gfx::Paint strokePaint;
        float lineWidthVal = 1.0f;
        float globalAlphaVal = 1.0f;
        int lineCapVal = 0;    // butt
        int lineJoinVal = 0;   // miter
        float miterLimitVal = 10.0f;
        int compositeOp = 0;   // source-over
        std::string fontStr = "16px sans-serif";
        int textAlignVal = 0;
        int textBaselineVal = 0;
        int directionVal = 0;
        std::string letterSpacingStr = "0px", wordSpacingStr = "0px", fontKerning = "auto", textRendering = "auto";
        float shadowBlurVal = 0;
        gfx::Color shadowColor{0, 0, 0, 0};
        float shadowOX = 0, shadowOY = 0;
        bool imgSmooth = true;
        int smoothQuality = 0;  // low
        std::vector<float> lineDash;
        float lineDashOffset = 0;
        std::shared_ptr<CanvasPatternData> fillPattern;
        std::shared_ptr<CanvasPatternData> strokePattern;
        std::string filterStr = "none";
        gfx::FilterRef filter;
    };

    static State defaultState();

    State state_ = defaultState();
    std::vector<State> stateStack_;
    std::function<void()> resetHook_;

    // Deferred command buffer — recorded during JS, replayed during rasterize()
    std::vector<CanvasCmd> commands_;

    // Current path
    gfx::Path path_;

    // Current font, resolved from state_.fontStr by applyFont().
    gfx::Font font_;

    // Font cache (CSS string -> font). The parsed family and style ride
    // along because the shaper needs what was *asked for*, not just what was
    // resolved: font fallback for a codepoint the chosen face lacks is driven
    // by the requested family list and style.
    struct FontCacheEntry {
        gfx::Font font;
        std::string family;
        gfx::FontStyle style;
    };
    std::unordered_map<std::string, FontCacheEntry> fontCache_;
    uint64_t fontGeneration_ = 0;   // of the renderer's faces the cache was made with
    std::string fontFamily_ = "sans-serif";
    gfx::FontStyle fontStyle_;

    // Shaping state, owned by this scene and touched only from the JS thread
    // that records commands — the same thread-affine-by-ownership rule the
    // renderers follow for their own shapers. The canvas worker only ever
    // replays a TextBlob, which never changes.
    render::FontFallbackCache fallbackCache_;
    render::TextShapingEngine shaper_;
    // font_ again, when the page's faces have changed since it was resolved.
    void refreshFont();
    // Shape `text` with the current font against the current direction, or
    // null when there is nothing to draw. The pointer belongs to shaper_ and
    // dies at the next shape() that misses — use it and drop it.
    const render::ShapedRun* shapeCurrent(std::string_view text);
    void setSpacing(std::string& to, const std::string& length);
    render::Spacing spacing() const;
    render::TextDirection baseDirection() const;
    // Normalized OS/2 typographic ascent/descent — the em box. Returns false
    // when it had to fall back to the hhea ratio.
    bool typoMetrics(float& ascent, float& descent) const;
    void recordText(bool stroke, const std::string& text, float x, float y, float maxWidth = -1.0f);

    // Commands handed to the engine's raster thread (stageCommandsForRaster).
    std::vector<CanvasCmd> stagedCommands_;
    std::atomic<bool> stagedRasterOnly_{false};
    mutable std::recursive_mutex sceneMu_;
};

} // namespace bro::canvas
