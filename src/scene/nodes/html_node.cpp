#include "scene/nodes/html_node.h"
#include "dom/document.h"
#include "dom/element.h"
#include "render/skia_backend.h"
#include "layout/draw_traversal.h"
#include "layout/image_loading.h"
#include "layout/skia_text_metrics.h"
#include "util/log.h"

#include <include/core/SkSurface.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkImageInfo.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace bro::scene {

// Minimal HTML shell used to bootstrap a standalone Document. Users mutate
// root_ directly (via innerHTML / appendChild / setTextContent); we keep a
// <body> around so layout has a sensible containing block.
static constexpr const char* kShellHtml =
    "<!DOCTYPE html><html><body><div id='__bro_html_node_root__'></div></body></html>";

// Minimal UA stylesheet — just enough for common HUD/label content. Scene
// library can't depend on engine::kDefaultStyles (engine depends on scene),
// so we keep a trimmed-down copy here. A scene's shared stylesheet
// (SceneGraph::setHtmlStyle) or an inline <style> adds the page's own.
// A root that fits its content shrink-wraps it, at the box's top-left.
static constexpr const char* kShellUaCss = R"CSS(
html, body { display: block; margin: 0; padding: 0; }
div, p, section, article, header, footer, main, h1, h2, h3, h4, h5, h6, ul, ol, li, blockquote, table, tr, td, th { display: block; }
span, a, b, i, em, strong, small, code { display: inline; }
img, input, button, select, textarea { display: inline-block; }
head, title, meta, link, style, script { display: none; }
b, strong { font-weight: bold; }
i, em { font-style: italic; }
[data-bro-fit] { position: absolute; left: 0; top: 0; }
)CSS";

// The box a fitting root is laid out in: its content wraps well inside it.
static constexpr float kFitRoom = 4096.0f;

HtmlNode::HtmlNode(const std::string& name) : SceneNode(name) {
    doc_ = std::make_unique<dom::Document>();
    doc_->parse(kShellHtml, std::string(), kShellUaCss);
    root_ = doc_->getElementById("__bro_html_node_root__");
    if (!root_) {
        // Shouldn't happen; keep a non-null fallback so JS bindings can safely
        // return the root without null checks.
        root_ = doc_->body();
    }
}

HtmlNode::~HtmlNode() { *alive_ = false; }

void HtmlNode::setHtml(const std::string& html) {
    if (!doc_ || !root_) return;
    doc_->parseInnerHTML(root_, html);
    doc_->markDirty();
    dirty_ = true;
}

void HtmlNode::setBasePath(const std::string& path) {
    if (doc_) doc_->setBasePath(path);
    dirty_ = true;
}

void HtmlNode::setLayoutSize(float w, float h) {
    // Tiny layout sizes produce degenerate surfaces; clamp to at least 1 px.
    layoutW_ = std::max(1.0f, w);
    layoutH_ = std::max(1.0f, h);
    fit_ = false;
    if (root_) root_->removeAttribute("data-bro-fit");
    dirty_ = true;
}

void HtmlNode::setFitContent(bool fit) {
    if (fit == fit_) return;
    fit_ = fit;
    if (root_) {
        if (fit) root_->setAttribute("data-bro-fit", "");
        else root_->removeAttribute("data-bro-fit");
    }
    dirty_ = true;
}

void HtmlNode::setPxPerUnit(float p) {
    // Scale only — doesn't require a re-raster.
    pxPerUnit_ = (p > 0.0f) ? p : 100.0f;
}

void HtmlNode::setScreen(bool screen) {
    if (screen == screen_) return;
    screen_ = screen;
    dirty_ = true;
}

bromath::Vec3 HtmlNode::anchorPoint() const {
    if (hasWorldAnchor()) return worldAnchor();
    const bromath::Mat4& m = worldMatrix();
    return {m.at(0, 3), m.at(1, 3), m.at(2, 3)};
}

bool HtmlNode::isHtmlDirty() const {
    // Imperative JS edits via root() dirty the document, not this flag.
    return dirty_ || (doc_ && doc_->isDirty());
}

// Begin the loads of the subtree's <img>s (as the page's replaced elements
// do), and raster again once each one still decoding has landed.
void HtmlNode::loadImages() {
    auto walk = [&](auto& self, dom::Node* n) -> void {
        for (dom::Node* c : n->childNodes()) {
            if (c->nodeType() != dom::NodeType::Element) continue;
            auto* el = static_cast<dom::Element*>(c);
            const auto& tag = el->tagName();
            if (tag == "IMG" || tag == "img") {
                const std::string src = el->getAttribute("src");
                if (src != el->imageProbedSrc()) {
                    layout::loadImageElement(el, src);
                    if (!el->imageComplete()) {
                        std::weak_ptr<bool> alive = alive_;
                        layout::whenImageSettled(el, [this, alive](bool) {
                            if (auto a = alive.lock(); a && *a) dirty_ = true;
                        });
                    }
                }
            }
            self(self, c);
        }
    };
    walk(walk, root_);
}

void HtmlNode::materializePending(render::SkiaRenderer* renderer, float deviceScale,
                                  const std::shared_ptr<const htmlayout::css::Stylesheet>& sheet,
                                  uint64_t sheetGeneration) {
    if (!doc_ || !renderer) return;
    if (sheetGeneration != sheetGeneration_) {
        sheetGeneration_ = sheetGeneration;
        if (sheet) doc_->setAdoptedSheet(*sheet);
        else doc_->setAdoptedSheets(nullptr, {});
        dirty_ = true;
    }
    if (screen_ && deviceScale != imageScale_) dirty_ = true;
    if (!isHtmlDirty()) return;

    loadImages();
    layout::SkiaTextMetrics metrics(renderer);
    doc_->resolveStyles();
    if (fit_) {
        // The root's border box (at 0,0), and what its content overflows it
        // by on any side (its subtree's hit bounds: a label wider than the
        // card it is centred under reaches out left as well as right).
        doc_->performLayout(kFitRoom, kFitRoom, metrics);
        const auto& b = root_->layoutBox();
        float l = 0.0f, t = 0.0f, r = b.fullWidth(), btm = b.fullHeight();
        if (const auto& hb = b.hitBounds; hb.width >= 0.0f) {
            l = std::min(l, hb.x), t = std::min(t, hb.y);
            r = std::max(r, hb.x + hb.width), btm = std::max(btm, hb.y + hb.height);
        }
        fitX_ = std::floor(l), fitY_ = std::floor(t);
        layoutW_ = std::max(1.0f, std::ceil(r) - fitX_);
        layoutH_ = std::max(1.0f, std::ceil(btm) - fitY_);
    } else {
        fitX_ = fitY_ = 0.0f;
        doc_->performLayout(std::ceil(layoutW_), std::ceil(layoutH_), metrics);
    }
    doc_->clearDirty();
    dirty_ = false;

    if (screen_) rasterScreen(renderer, deviceScale, layoutW_, layoutH_);
    else rasterWorld(renderer, std::max(1, (int)std::ceil(layoutW_)), std::max(1, (int)std::ceil(layoutH_)));
    bumpChangeGeneration();
}

void HtmlNode::rasterScreen(render::SkiaRenderer* renderer, float deviceScale, float w, float h) {
    if (!renderer->skiaGpu()) return;
    const float s = deviceScale > 0.0f ? deviceScale : 1.0f;
    const int pw = std::max(1, (int)std::ceil(w * s)), ph = std::max(1, (int)std::ceil(h * s));
    // Drawn into the spare while the compositor may still hold the last
    // image; the two swap after.
    renderer->fitLayerSurface(spare_, pw, ph);
    if (!spare_.surface) return;
    const float prevScale = renderer->deviceScale();
    renderer->setDeviceScale(s);
    sk_sp<SkSurface> prev = renderer->switchSurface(spare_.surface);
    {
        layout::DrawTraversal dt(renderer);
        dt.setBasePath(doc_->basePath());
        if (dom::Element* drawRoot = doc_->documentElement())
            dt.draw(drawRoot, -fitX_, -fitY_, (int)std::ceil(w), (int)std::ceil(h));
    }
    // Switching away finishes it (outside a frame): ready to sample.
    renderer->switchSurface(prev);
    renderer->setDeviceScale(prevScale);
    image_ = spare_.image;
    imageScale_ = s;
    std::swap(surface_, spare_);
}

void HtmlNode::rasterWorld(render::SkiaRenderer* renderer, int w, int h) {
    // CPU-backed SkSurface. We read the pixels back for the scene renderer
    // to upload rather than using a GPU-backed surface, to keep this
    // independent of which GPU context the caller's renderer owns.
    SkImageInfo info = SkImageInfo::MakeN32Premul(w, h);
    sk_sp<SkSurface> cpuSurface = SkSurfaces::Raster(info);
    if (!cpuSurface) {
        LOG_ERROR("HtmlNode: failed to create CPU SkSurface (%dx%d)", w, h);
        return;
    }
    cpuSurface->getCanvas()->clear(SK_ColorTRANSPARENT);

    // Hand the caller's renderer our surface for this draw pass, then restore.
    const float prevScale = renderer->deviceScale();
    renderer->setDeviceScale(1.0f);
    sk_sp<SkSurface> prev = renderer->switchSurface(cpuSurface);
    {
        layout::DrawTraversal dt(renderer);
        dt.setBasePath(doc_->basePath());
        dom::Element* drawRoot = doc_->documentElement();
        if (drawRoot) dt.draw(drawRoot, -fitX_, -fitY_, w, h);
    }
    renderer->switchSurface(prev);
    renderer->setDeviceScale(prevScale);

    // Read out premultiplied RGBA. The billboard fragment shader expects
    // premultiplied, so RGBA8 + premul data needs no format conversion.
    const size_t rowBytes = (size_t)w * 4u;
    std::vector<uint8_t> buf((size_t)h * rowBytes);
    SkImageInfo readInfo = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType,
                                             kPremul_SkAlphaType);
    if (!cpuSurface->readPixels(readInfo, buf.data(), rowBytes, 0, 0)) {
        LOG_ERROR("HtmlNode: readPixels failed");
        return;
    }
    texture_.adopt(w, h, std::move(buf));
}

} // namespace bro::scene
