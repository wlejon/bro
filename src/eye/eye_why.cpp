#include "eye/eye_why.h"
#include "eye/eye_color.h"
#include "eye/eye_probe.h"

#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include <bromath/aabb.h>
#include <bromath/mat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <map>

namespace bro::eye {
namespace {

using namespace color;
using scene::SceneNode;
using Type = SceneNode::Type;

// Under this a change of a pixel is the renderer's own unrest.
constexpr double kPixelChange = 1.2;
// A thing whose pixels differ from what is behind them by less is there and not noticed.
constexpr double kNoticed = 3.0;

std::string nameOf(const SceneNode& n) {
    return !n.name().empty() ? n.name() : "node#" + std::to_string(n.id());
}

std::string format(const char* f, ...) {
    char buf[640];
    va_list args;
    va_start(args, f);
    std::vsnprintf(buf, sizeof buf, f, args);
    va_end(args);
    return buf;
}

bool finite(const bromath::Mat4& m) {
    return std::all_of(std::begin(m.data), std::end(m.data), [](float v) { return std::isfinite(v); });
}

bool draws(Type t) { return t != Type::Base && t != Type::Light && t != Type::Camera && t != Type::ReflectionProbe && t != Type::InteriorVolume; }

struct Picture {
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
};

// Drawn a few times over: temporal antialiasing and the gathered bounce light
// still hold what was there before.
Picture draw(scene::SceneGraph& graph, int times) {
    Picture p;
    for (int i = 0; i < times; ++i) graph.renderForRead();
    p.rgba = graph.readTonemapPixelsRGBA(p.w, p.h);
    return p;
}

struct Rect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};

struct Change {
    int pixels = 0;
    double contrast = 0.0;
    double lightness = 0.0;  // of the first picture's changed pixels
    Rect box;
};

Change changeBetween(const Picture& a, const Picture& b, const Rect& in) {
    Change c;
    if (a.rgba.empty() || a.w != b.w || a.h != b.h) return c;
    c.box = {a.w, a.h, 0, 0};
    for (int y = std::max(0, in.y0); y < std::min(a.h, in.y1); ++y) {
        for (int x = std::max(0, in.x0); x < std::min(a.w, in.x1); ++x) {
            const size_t at = (static_cast<size_t>(y) * a.w + x) * 4;
            const uint8_t *p = &a.rgba[at], *q = &b.rgba[at];
            if (p[0] == q[0] && p[1] == q[1] && p[2] == q[2]) continue;
            const Oklab lab = srgbToOklab(p[0], p[1], p[2]);
            const double d = oklabDeltaE(lab, srgbToOklab(q[0], q[1], q[2]));
            if (d < kPixelChange) continue;
            ++c.pixels;
            c.contrast += d;
            c.lightness += lab.L;
            c.box = {std::min(c.box.x0, x), std::min(c.box.y0, y), std::max(c.box.x1, x + 1), std::max(c.box.y1, y + 1)};
        }
    }
    if (c.pixels) c.contrast /= c.pixels, c.lightness /= c.pixels;
    else c.box = {};
    return c;
}

// Puts back every visible flag it changed.
class Hiding {
public:
    ~Hiding() { restore(); }
    void hide(SceneNode& n) {
        if (!n.visible()) return;
        n.setVisible(false);
        hidden_.push_back(&n);
    }
    void restore() {
        for (SceneNode* n : hidden_) n->setVisible(true);
        hidden_.clear();
    }

private:
    std::vector<SceneNode*> hidden_;
};

// Where a box in the world falls in the picture.
struct Placement {
    int behind = 0, nearer = 0, beyond = 0;          // corners, of 8
    int left = 0, right = 0, above = 0, below = 0;  // of those in front
    double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;  // pixels, of those in front
    double nearest = 1e30, farthest = -1e30;               // along the view
};

Placement place(const scene::SceneGraph& g, const bromath::AABB3& b, int w, int h) {
    Placement p;
    for (int i = 0; i < 8; ++i) {
        const double c[3] = {i & 1 ? b.max.x : b.min.x, i & 2 ? b.max.y : b.min.y, i & 4 ? b.max.z : b.min.z};
        double v[4], clip[4];
        const auto apply = [](const bromath::Mat4& m, const double in[4], double out[4]) {
            for (int r = 0; r < 4; ++r) out[r] = m.at(r, 0) * in[0] + m.at(r, 1) * in[1] + m.at(r, 2) * in[2] + m.at(r, 3) * in[3];
        };
        const double world[4] = {c[0], c[1], c[2], 1.0};
        apply(g.viewMatrix(), world, v);
        apply(g.projectionMatrix(), v, clip);
        const double along = -v[2];
        p.nearest = std::min(p.nearest, along);
        p.farthest = std::max(p.farthest, along);
        if (along <= 0.0) ++p.behind;
        else if (along < g.cameraNearZ()) ++p.nearer;
        if (along > g.cameraFarZ()) ++p.beyond;
        if (along <= 0.0 || clip[3] <= 0.0) continue;
        const double x = clip[0] / clip[3], y = clip[1] / clip[3];
        p.left += x < -1.0, p.right += x > 1.0, p.below += y < -1.0, p.above += y > 1.0;
        p.x0 = std::min(p.x0, (x + 1) * 0.5 * w), p.x1 = std::max(p.x1, (x + 1) * 0.5 * w);
        p.y0 = std::min(p.y0, (1 - y) * 0.5 * h), p.y1 = std::max(p.y1, (1 - y) * 0.5 * h);
    }
    return p;
}

// What stops the node's own geometry from ever being drawn, whoever looks.
bool emptyReason(SceneNode& n, std::string& kind, std::string& say) {
    const float* color = nullptr;
    float cutoff = 0.0f;
    if (n.type() == Type::Mesh) {
        auto& m = static_cast<scene::MeshNode&>(n);
        if (m.mesh().positions.empty()) {
            kind = "no-geometry", say = "its mesh has no vertices";
            return true;
        }
        color = m.color(), cutoff = m.alphaCutoff();
    } else if (n.type() == Type::InstancedMesh) {
        auto& m = static_cast<scene::InstancedMeshNode&>(n);
        if (m.instanceCount() == 0) {
            kind = "no-instances", say = "it has no instances";
            return true;
        }
        color = m.color(), cutoff = m.alphaCutoff();
    }
    if (color && color[3] <= 0.0f) {
        kind = "transparent", say = "its color's alpha is 0";
        return true;
    }
    if (color && cutoff > 0.0f && color[3] < cutoff) {
        kind = "transparent", say = format("its alpha, %.2f, is under its alphaCutoff, %.2f: every fragment is dropped", color[3], cutoff);
        return true;
    }
    return false;
}

}  // namespace

EyeWhyResult whyUnseen(scene::SceneGraph& graph, SceneNode& node) {
    EyeWhyResult out;
    out.width = graph.canvasWidth(), out.height = graph.canvasHeight();
    const auto because = [&](const char* kind, std::string message, const SceneNode* about = nullptr) {
        out.reasons.push_back({kind, std::move(message), about && about != &node ? nameOf(*about) : std::string()});
    };

    // --- What its own state and its parents' say ---
    const SceneNode* top = &node;
    while (top->parent()) top = top->parent();
    if (top != graph.root()) {
        because("detached", "it is not in the scene: neither it nor a parent was added to one", top);
        return out;
    }
    for (SceneNode* n = &node; n; n = n->parent())
        if (!n->visible()) because("hidden", (n == &node ? "its" : nameOf(*n) + "'s") + std::string(" visible is false"), n);
    for (SceneNode* n = &node; n; n = n->parent()) {
        const auto& s = n->scale();
        if (s.x == 0.0f || s.y == 0.0f || s.z == 0.0f)
            because("flat", format("%s scale is (%g, %g, %g)", (n == &node ? std::string("its") : nameOf(*n) + "'s").c_str(), s.x, s.y, s.z), n);
    }
    if (!finite(node.worldMatrix())) {
        because("not-a-number", "its place in the world is not a number: something set its position, rotation or scale from a NaN or an infinity");
        return out;
    }
    graph.renderForRead();  // the camera's matrices and the distance gates as they are drawn
    for (SceneNode* n = &node; n; n = n->parent()) {
        if (!n->hasVisibilityRange() || n->rangeGateOpen()) continue;
        const auto& m = n->worldMatrix();
        const float d = bromath::vlen(bromath::Vec3{m.at(0, 3), m.at(1, 3), m.at(2, 3)} - graph.cameraEye());
        because("out-of-range", format("%s visibility range is %g to %g and the camera is %.3g away",
                                       (n == &node ? std::string("its") : nameOf(*n) + "'s").c_str(), n->visibilityRangeBegin(),
                                       n->visibilityRangeEnd(), d), n);
    }

    // --- What there is to draw, and where it is ---
    std::vector<SceneNode*> parts;
    bromath::AABB3 bounds = bromath::aempty3();
    bool bounded = false;
    int drawable = 0;
    std::vector<EyeWhyReason> empties;
    node.traverse([&](SceneNode* n) {
        if (!draws(n->type())) return;
        ++drawable;
        std::string kind, say;
        if (emptyReason(*n, kind, say)) {
            empties.push_back({kind, say, n == &node ? "" : nameOf(*n)});
            return;
        }
        parts.push_back(n);
        if (const auto b = graph.renderer().nodeWorldBounds(n, false); b && std::isfinite(b->min.x) && std::isfinite(b->max.x)) {
            bounds = bromath::amerge(bounds, *b);
            bounded = true;
        }
    });
    if (!drawable) {
        because("nothing-to-draw", node.children().empty() ? "it is an empty group: it has no geometry and no children"
                                                           : "it is a group and nothing under it draws");
        return out;
    }
    if (parts.empty()) {
        out.reasons.insert(out.reasons.end(), empties.begin(), empties.end());
        return out;
    }

    const int w = out.width, h = out.height;
    Rect where{0, 0, w, h};
    if (bounded) {
        const Placement p = place(graph, bounds, w, h);
        const auto c = (bounds.min + bounds.max) * 0.5f;
        const std::string at = format("it is around (%.3g, %.3g, %.3g), %.3g by %.3g by %.3g, and the camera is at (%.3g, %.3g, %.3g)", c.x,
                                      c.y, c.z, bounds.max.x - bounds.min.x, bounds.max.y - bounds.min.y, bounds.max.z - bounds.min.z,
                                      graph.cameraEye().x, graph.cameraEye().y, graph.cameraEye().z);
        const int front = 8 - p.behind;
        if (p.behind == 8) because("behind-camera", "it is behind the camera: " + at);
        else if (p.behind + p.nearer == 8)
            because("too-near", format("all of it is nearer than the camera's near plane, %g: it ends %.3g in front of the camera", graph.cameraNearZ(), p.farthest));
        else if (p.beyond == 8)
            because("too-far", format("all of it is past the camera's far plane, %g: it begins %.4g away", graph.cameraFarZ(), p.nearest));
        else if (p.left == front || p.right == front || p.above == front || p.below == front) {
            const char* side = p.left == front ? "left" : p.right == front ? "right" : p.above == front ? "top" : "bottom";
            const double by = p.left == front ? -p.x1 : p.right == front ? p.x0 - w : p.above == front ? -p.y1 : p.y0 - h;
            because("off-screen", format("it is off the %s of the picture by %.0f of its %d pixels: ", side, by,
                                         p.left == front || p.right == front ? w : h) + at);
        } else if (!p.behind && p.x1 - p.x0 < 1.5 && p.y1 - p.y0 < 1.5) {
            because("too-small", format("it is %.2g by %.2g pixels in the picture: ", p.x1 - p.x0, p.y1 - p.y0) + at);
        }
        // A corner behind the camera says nothing of where in the picture it ends.
        if (!p.behind)
            where = {static_cast<int>(std::clamp(p.x0 - 3, 0.0, double(w))), static_cast<int>(std::clamp(p.y0 - 3, 0.0, double(h))),
                     static_cast<int>(std::clamp(p.x1 + 4, 0.0, double(w))), static_cast<int>(std::clamp(p.y1 + 4, 0.0, double(h)))};
    }
    if (!out.reasons.empty()) return out;

    // --- What the pictures say ---
    Hiding hiding;
    const Picture with = draw(graph, 4);
    if (with.rgba.empty()) {
        because("no-picture", "the scene drew nothing: it has no camera, or its canvas has no size");
        return out;
    }
    out.width = with.w, out.height = with.h;
    if (with.w != w || with.h != h) where = {0, 0, with.w, with.h};
    hiding.hide(node);
    const Picture without = draw(graph, 4);
    const Change change = changeBetween(with, without, where);
    out.pixels = change.pixels;
    out.contrast = change.contrast;
    out.box[0] = change.box.x0, out.box[1] = change.box.y0;
    out.box[2] = change.box.x1 - change.box.x0, out.box[3] = change.box.y1 - change.box.y0;
    // Fewer than a few pixels is an edge's, or noise.
    out.seen = change.pixels >= 4 && change.contrast >= kNoticed;
    if (out.seen) return out;

    // What stands before it, by rays to where its bounds are.
    std::map<std::string, int> before;
    int rays = 0;
    if (bounded) {
        for (int i = 0; i < 125; ++i) {
            const auto at = [](float lo, float hi, int k) { return lo + (hi - lo) * (k + 0.5f) / 5.0f; };
            const bromath::Vec3 to{at(bounds.min.x, bounds.max.x, i % 5), at(bounds.min.y, bounds.max.y, i / 5 % 5), at(bounds.min.z, bounds.max.z, i / 25)};
            const bromath::Vec3 d = to - graph.cameraEye();
            const float far = bromath::vlen(d);
            if (far < 1e-6f) continue;
            ++rays;
            const EyeProbeSample hit = probeRay(graph, graph.cameraEye(), d * (1.0f / far));
            if (hit.hit && hit.distance < far) ++before[hit.nodeName];
        }
    }
    hiding.restore();

    // Alone: every other thing that draws hidden (not its parents, nor what is under it).
    graph.root()->traverse([&](SceneNode* n) {
        if (!draws(n->type())) return;
        for (const SceneNode* up = n; up; up = up->parent())
            if (up == &node) return;
        for (const SceneNode* up = &node; up; up = up->parent())
            if (up == n) return;
        hiding.hide(*n);
    });
    const Picture alone = draw(graph, 4);
    hiding.hide(node);
    const Picture nothing = draw(graph, 4);
    const Change own = changeBetween(alone, nothing, where);
    node.setVisible(true);

    if (own.pixels >= 4) {
        std::vector<std::pair<int, std::string>> by;
        for (const auto& [name, count] : before) by.push_back({count, name});
        std::sort(by.rbegin(), by.rend());
        std::string names;
        for (size_t i = 0; i < by.size() && i < 3; ++i) names += (i ? ", " : "") + by[i].second;
        if (change.pixels < 4 || change.pixels * 20 < own.pixels) {
            because("covered", format("alone it covers %d pixels; in the scene, %d", own.pixels, change.pixels) +
                                   (names.empty() ? std::string() : ". In front of it: " + names));
            if (!by.empty()) out.reasons.back().node = by[0].second;
        } else {
            because("blends-in", format("it covers %d pixels and differs from what is behind them by %.1f (2 is just noticeable)%s",
                                        change.pixels, change.contrast,
                                        change.lightness < 0.12 ? "; it is almost black, so perhaps no light reaches it" : ""));
        }
        return out;
    }

    // Not even alone: which way its faces look, then the rest.
    std::vector<scene::MeshNode*> turned;
    for (SceneNode* n : parts)
        if (n->type() == Type::Mesh && !static_cast<scene::MeshNode*>(n)->twoSided()) turned.push_back(static_cast<scene::MeshNode*>(n));
    if (!turned.empty()) {
        for (auto* m : turned) m->setTwoSided(true);
        const Change both = changeBetween(draw(graph, 4), nothing, where);
        for (auto* m : turned) m->setTwoSided(false);
        if (both.pixels >= 4) {
            because("faces-away", format("its triangles face away from the camera (seen from both sides it covers %d pixels): "
                                         "their corners go clockwise seen from here, or the camera is inside it", both.pixels));
            return out;
        }
    }
    if (own.pixels || !empties.empty()) out.reasons.insert(out.reasons.end(), empties.begin(), empties.end());
    const bool custom = std::any_of(parts.begin(), parts.end(), [](SceneNode* n) {
        return (n->type() == Type::Mesh && static_cast<scene::MeshNode*>(n)->hasCustomShader()) ||
               (n->type() == Type::InstancedMesh && static_cast<scene::InstancedMeshNode*>(n)->hasCustomShader());
    });
    because("draws-nothing", custom ? "alone against the background it changes no pixel: its shader discards it, makes it transparent, or "
                                      "moves its vertices elsewhere"
                                    : "alone against the background it changes no pixel: it is the background's own color, or its texture's "
                                      "alpha leaves nothing of it");
    return out;
}

}  // namespace bro::eye
