#pragma once

#include "scene/scene_node.h"

#include "render/skia_image.h"
#include "scene/texture_source.h"

#include <memory>
#include <string>

namespace bro::dom { class Document; class Element; }
namespace bro::render { class SkiaRenderer; }
namespace htmlayout::css { struct Stylesheet; }

namespace bro::scene {

/// A scene node that owns a detached dom::Document + Element subtree and
/// shows it at a point of the world, in one of two ways:
///
///  * World (the default): rasterized on the CPU at its layout size and drawn
///    by the scene's billboard pass as a camera-facing quad in the world,
///    layoutWidth / pxPerUnit world units wide, lit and post-processed with
///    the rest of the scene.
///  * Screen: rasterized by Skia on the GPU at the display's device scale and
///    placed by the compositor over the scene's image, after its post-process,
///    at the screen point its anchor projects to that frame (the box's
///    (anchorX, anchorY) fraction on it, moved by `offset` CSS px), pixel for
///    pixel, its size in CSS px whatever the distance: a HUD element. Where it
///    lands is decided when the scene renders, from the camera that frame drew
///    with, so it never trails the view. Moving it, or its anchor, costs no
///    raster and no layout; only a change to its DOM rasters it again.
///
/// Its anchor is the worldAnchor when one is set, else the node's own world
/// position (a child of a mesh node rides with it). The node's subtree is the
/// shell's root element (root()): the HTML given, or what JS puts there.
/// A screen node given no layout size fits its content.
///
/// Threading: the detached Document is main-thread-only. JS mutations,
/// style resolution, layout and paint all run on the main thread.
class HtmlNode : public SceneNode {
public:
    explicit HtmlNode(const std::string& name = "");
    ~HtmlNode() override;   // out of line: dom::Document is incomplete here

    HtmlNode(const HtmlNode&) = delete;
    HtmlNode& operator=(const HtmlNode&) = delete;

    Type type() const override { return Type::Html; }

    /// Root element for imperative JS mutation. Never null after construction.
    dom::Element* root() const { return root_; }
    dom::Document* document() const { return doc_.get(); }

    /// Replace the root's children from an HTML string.
    void setHtml(const std::string& html);

    /// Relative URLs in the subtree (an <img>'s src) resolve against this.
    void setBasePath(const std::string& path);

    /// Layout size in CSS pixels. A world node's raster surface is this size;
    /// its billboard spans (w / pxPerUnit) × (h / pxPerUnit) world units.
    void setLayoutSize(float w, float h);
    float layoutWidth() const { return layoutW_; }
    float layoutHeight() const { return layoutH_; }

    /// Size the box to its content at each raster (the root shrink-wraps what
    /// it holds) instead of a fixed layout size. Screen nodes without one.
    void setFitContent(bool fit);
    bool fitContent() const { return fit_; }
    /// Where a fitted box's top-left stands in its document (content
    /// overflowing the root's left or top edge puts it below 0); 0 unfitted.
    /// A point of the box is this much plus its box coordinates in the document.
    float fitX() const { return fitX_; }
    float fitY() const { return fitY_; }

    /// CSS pixels per world-unit. Bigger value = smaller billboard.
    void setPxPerUnit(float p);
    float pxPerUnit() const { return pxPerUnit_; }

    /// Screen placement (see the class comment).
    void setScreen(bool screen);
    bool screen() const { return screen_; }
    void setAnchor(float ax, float ay) { anchorX_ = ax; anchorY_ = ay; }
    float anchorX() const { return anchorX_; }
    float anchorY() const { return anchorY_; }
    void setOffset(float x, float y) { offsetX_ = x; offsetY_ = y; }
    float offsetX() const { return offsetX_; }
    float offsetY() const { return offsetY_; }
    void setOpacity(float a) { opacity_ = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a; }
    float opacity() const { return opacity_; }

    /// Where it stands in the world this frame: worldAnchor, or its own
    /// world position.
    bromath::Vec3 anchorPoint() const;

    /// Mark the DOM subtree dirty so it re-rasterizes next frame.
    void markHtmlDirty() { dirty_ = true; }
    bool isHtmlDirty() const;

    /// If dirty, resolve styles + layout + paint the subtree: a world node's
    /// into texture(), a screen node's into image() at `deviceScale`. `sheet`
    /// (the scene's shared stylesheet, may be null) is adopted by the
    /// document when `sheetGeneration` moves. Must run on the main thread
    /// with a Skia renderer registered on it.
    void materializePending(render::SkiaRenderer* renderer, float deviceScale,
                            const std::shared_ptr<const htmlayout::css::Stylesheet>& sheet,
                            uint64_t sheetGeneration);

    /// A world node's last raster: premultiplied RGBA8, layout-size pixels.
    const NodeTexture& texture() const { return texture_; }

    /// A screen node's last raster, device px (null before the first), and
    /// the device scale it was drawn at.
    const render::SkiaImageRef& image() const { return image_; }
    float imageScale() const { return imageScale_; }

private:
    void loadImages();
    void rasterWorld(render::SkiaRenderer* renderer, int w, int h);
    void rasterScreen(render::SkiaRenderer* renderer, float deviceScale, float w, float h);

    std::unique_ptr<dom::Document> doc_;
    dom::Element* root_ = nullptr;

    float layoutW_ = 200.0f;
    float layoutH_ = 50.0f;
    float pxPerUnit_ = 100.0f;
    bool fit_ = false;
    float fitX_ = 0.0f, fitY_ = 0.0f;

    bool screen_ = false;
    float anchorX_ = 0.5f, anchorY_ = 0.5f;
    float offsetX_ = 0.0f, offsetY_ = 0.0f;
    float opacity_ = 1.0f;

    bool dirty_ = true;
    uint64_t sheetGeneration_ = 0;
    // Shared with the settle callbacks of the images it waits on: they mark
    // the node dirty only while it lives.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

    NodeTexture texture_;

    render::LayerSurface surface_, spare_;
    render::SkiaImageRef image_;
    float imageScale_ = 1.0f;
};

} // namespace bro::scene
