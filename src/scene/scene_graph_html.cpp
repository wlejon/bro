// The scene graph's HtmlNodes: their rasters (materializeHtmlNodes, before
// the render), where the screen nodes land (placeScreenHtml, at the render,
// from the camera it drew with), the stylesheet they share, and picking.

#include "scene/scene_graph.h"
#include "render/surface_renderer.h"
#include "scene/nodes/html_node.h"
#include "scene/nodes/sprite_node.h"

#include "css/parser.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bro::scene {

using bromath::Vec3;

namespace {

// Shown: it and every ancestor visible (a hidden parent hides what rides on it).
bool shownInTree(const SceneNode* n) {
    for (; n; n = n->parent())
        if (!n->renderVisible()) return false;
    return true;
}

} // namespace

void SceneGraph::setHtmlStyle(const std::string& css) {
    htmlSheet_ = css.empty() ? nullptr
                             : std::make_shared<const htmlayout::css::Stylesheet>(htmlayout::css::parse(css));
    ++htmlSheetGeneration_;
}

void SceneGraph::placeScreenHtml() {
    screenHtml_.clear();
    for (auto& [id, node] : nodes_) {
        if (!node || node->type() != SceneNode::Type::Html) continue;
        auto* hn = static_cast<HtmlNode*>(node.get());
        if (!hn->screen() || !hn->image() || hn->opacity() <= 0.0f || !shownInTree(hn)) continue;
        float px = 0.0f, py = 0.0f, depth = 0.0f;
        if (!projectLocal(hn->anchorPoint(), px, py, depth) || depth <= 0.0f) continue;
        const float w = hn->layoutWidth(), h = hn->layoutHeight();
        const float x = px - hn->anchorX() * w + hn->offsetX();
        const float y = py - hn->anchorY() * h + hn->offsetY();
        if (x >= canvasWidth_ || y >= canvasHeight_ || x + w <= 0.0f || y + h <= 0.0f) continue;
        screenHtml_.push_back({hn, hn->image(), x, y, w, h, depth, hn->opacity()});
    }
    // Far first, so the nearer is drawn over it; ties in creation order.
    std::sort(screenHtml_.begin(), screenHtml_.end(), [](const ScreenHtml& a, const ScreenHtml& b) {
        if (a.depth != b.depth) return a.depth > b.depth;
        return a.node->id() < b.node->id();
    });
}

bool SceneGraph::pickHtmlNode(float canvasLocalX, float canvasLocalY,
                              HtmlNodePick& out) const {
    std::vector<HtmlNodePick> hits;
    pickHtmlNodes(canvasLocalX, canvasLocalY, hits);
    if (hits.empty()) return false;
    out = hits.front();
    return true;
}

void SceneGraph::pickHtmlNodes(float canvasLocalX, float canvasLocalY,
                               std::vector<HtmlNodePick>& out) const {
    out.clear();
    // Screen nodes, over everything: the nearest drawn last, so first here.
    for (auto it = screenHtml_.rbegin(); it != screenHtml_.rend(); ++it) {
        const ScreenHtml& s = *it;
        if (canvasLocalX < s.x || canvasLocalY < s.y || canvasLocalX >= s.x + s.w || canvasLocalY >= s.y + s.h)
            continue;
        HtmlNodePick pick;
        pick.node = s.node;
        pick.localPxX = canvasLocalX - s.x + s.node->fitX();
        pick.localPxY = canvasLocalY - s.y + s.node->fitY();
        pick.distance = s.depth;
        out.push_back(pick);
    }

    Vec3 rayOrigin, rayDir;
    if (!unprojectLocal(canvasLocalX, canvasLocalY, rayOrigin, rayDir)) {
        return;
    }

    // Camera basis vectors — match the full-face billboard orientation
    // used in renderBillboardNode. YLock can drift the visible quad
    // slightly off the picking quad when the camera nears vertical, but
    // full-face is the common case and full-face picking is consistent
    // with what the user sees most of the time.
    const Vec3 camRight  {viewMatrix_.at(0, 0), viewMatrix_.at(0, 1), viewMatrix_.at(0, 2)};
    const Vec3 camUp     {viewMatrix_.at(1, 0), viewMatrix_.at(1, 1), viewMatrix_.at(1, 2)};
    const Vec3 quadNormal{
        camRight.y * camUp.z - camRight.z * camUp.y,
        camRight.z * camUp.x - camRight.x * camUp.z,
        camRight.x * camUp.y - camRight.y * camUp.x,
    };

    std::vector<HtmlNodePick> world;
    for (auto& [id, node] : nodes_) {
        if (!node) continue;
        if (node->type() != SceneNode::Type::Html) continue;
        // shownInTree: a hidden or range-gated-out billboard (or one under a
        // hidden ancestor) isn't drawn, so it must not catch clicks either.
        if (!shownInTree(node.get())) continue;
        if (!node->hasWorldAnchor()) continue;

        auto* hn = static_cast<HtmlNode*>(node.get());
        if (hn->screen()) continue;
        float ppu = hn->pxPerUnit();
        if (ppu <= 0.0f) ppu = 100.0f;
        const Vec3& scl = node->scale();
        const float halfW = 0.5f * (hn->layoutWidth()  / ppu) * scl.x;
        const float halfH = 0.5f * (hn->layoutHeight() / ppu) * scl.y;
        if (halfW <= 0.0f || halfH <= 0.0f) continue;

        const Vec3 anchor = node->worldAnchor();

        // Ray-plane intersection: t = (anchor - origin) · n / (dir · n).
        const Vec3 toAnchor{anchor.x - rayOrigin.x,
                            anchor.y - rayOrigin.y,
                            anchor.z - rayOrigin.z};
        const float denom = rayDir.x * quadNormal.x
                          + rayDir.y * quadNormal.y
                          + rayDir.z * quadNormal.z;
        if (std::fabs(denom) < 1e-6f) continue;  // ray parallel to quad
        const float t = (toAnchor.x * quadNormal.x
                       + toAnchor.y * quadNormal.y
                       + toAnchor.z * quadNormal.z) / denom;
        if (t <= 0.0f) continue;

        const Vec3 hitWorld{rayOrigin.x + rayDir.x * t,
                            rayOrigin.y + rayDir.y * t,
                            rayOrigin.z + rayDir.z * t};
        const Vec3 offset{hitWorld.x - anchor.x,
                          hitWorld.y - anchor.y,
                          hitWorld.z - anchor.z};
        const float u = offset.x * camRight.x + offset.y * camRight.y + offset.z * camRight.z;
        const float v = offset.x * camUp.x    + offset.y * camUp.y    + offset.z * camUp.z;
        if (std::fabs(u) > halfW || std::fabs(v) > halfH) continue;

        // Convert quad-local (u,v) in world units to top-left CSS pixels.
        // u is along camRight (positive = right); v is along camUp (positive
        // = up). The raster surface is top-down, so flip v.
        const float fx = (u / halfW) * 0.5f + 0.5f;          // 0..1, left→right
        const float fy = 0.5f - (v / halfH) * 0.5f;          // 0..1, top→bottom
        HtmlNodePick pick;
        pick.node = hn;
        pick.localPxX = fx * hn->layoutWidth() + hn->fitX();
        pick.localPxY = fy * hn->layoutHeight() + hn->fitY();
        pick.distance = t;
        world.push_back(pick);
    }

    std::sort(world.begin(), world.end(),
              [](const HtmlNodePick& a, const HtmlNodePick& b) { return a.distance < b.distance; });
    out.insert(out.end(), world.begin(), world.end());
}

// ---------------------------------------------------------------------------
// HtmlNode rasterization — runs on the main thread before scene render
// so layout of the detached Documents stays serialized with JS mutations.
// ---------------------------------------------------------------------------

void SceneGraph::materializeHtmlNodes(render::SurfaceRenderer* renderer, float deviceScale) {
    if (!renderer) return;
    for (auto& [id, node] : nodes_) {
        if (node->type() == SceneNode::Type::Html) {
            auto* hn = static_cast<HtmlNode*>(node.get());
            hn->materializePending(renderer, deviceScale, htmlSheet_, htmlSheetGeneration_);
            continue;
        }
        // World-anchored sprites participate in the same 3D billboard pass
        // as HtmlNodes, so their image file must be decoded before scene
        // render. 2D-only sprites load lazily on the canvas path instead.
        if (node->type() == SceneNode::Type::Sprite && node->hasWorldAnchor()) {
            auto* sp = static_cast<SpriteNode*>(node.get());
            sp->ensureImageLoaded();
        }
    }
}

bool SceneGraph::hasPendingHtmlWork() const {
    for (auto& [id, node] : nodes_) {
        if (node->type() != SceneNode::Type::Html) continue;
        if (static_cast<HtmlNode*>(node.get())->isHtmlDirty()) return true;
    }
    return false;
}

} // namespace bro::scene
