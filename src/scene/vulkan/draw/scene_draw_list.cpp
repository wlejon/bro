#include "scene/vulkan/draw/scene_draw_list.h"

#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_view.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

/// Whether a box reaches the box round the cone from the eye to the place the
/// view is kept clear to, or round a building that goes as a whole.
bool inClearView(const ClearView& c, const SceneView& view, const bromath::AABB3& b) {
    const double eye[3] = {view.origin[0] + view.eye.x, view.origin[1] + view.eye.y, view.origin[2] + view.eye.z};
    const float lo[3] = {b.min.x, b.min.y, b.min.z}, hi[3] = {b.max.x, b.max.y, b.max.z};
    for (const ClearView::Box& box : c.boxes) {
        if (box.gone <= 0.0f) break;
        const double flat = std::hypot(box.half[0], box.half[2]), half[3] = {flat, box.half[1], flat};
        bool reaches = true;
        for (int i = 0; i < 3; ++i) {
            const double at = box.at[i] - view.origin[i];
            reaches = reaches && hi[i] >= at - half[i] && lo[i] <= at + half[i];
        }
        if (reaches) return true;
    }
    for (int i = 0; i < 3; ++i) {
        const double r = std::max<double>(c.radius, 0.45);
        const double from = std::min(eye[i], c.at[i]) - r - view.origin[i];
        const double to = std::max(eye[i], c.at[i]) + r - view.origin[i];
        if (hi[i] < from || lo[i] > to) return false;
    }
    return true;
}

// A coat's shells (MeshNode::Coat): the node's skinned draw again, an
// instance a shell, while it is near and at its finest level. Its hairs
// shorten over the last third of the way out to maxDist, so the coat does
// not come and go at once. Its fade out (far past any coat) is left off the
// shells, whose extra[0] is the coat's; a node fading in or clipped near has none.
void addShells(const SceneFrame& frame, const MeshNode& node, const MeshDraw& base, SceneDrawLists& lists) {
    if (!node.hasCoat() || (node.hasLodChain() && node.selectedLod() != 0)) return;
    if (base.push.extra[0] > 0.0f || (base.push.extra[0] < 0.0f && -base.push.extra[0] >= 4096.0f)) return;
    const MeshNode::Coat& c = node.coat();
    const bromath::Mat4& w = node.worldMatrix();
    const bromath::Vec3 at{w.at(0, 3), w.at(1, 3), w.at(2, 3)};
    const float d = bromath::vlen(at - frame.view.eye);
    if (!(d < c.maxDist)) return;
    const float fade = std::clamp((c.maxDist - d) / (0.34f * c.maxDist), 0.0f, 1.0f);
    const float mm = std::clamp(std::round(c.length * fade * 1000.0f), 0.0f, 999.0f);
    if (mm < 1.0f) return;
    const float shells = static_cast<float>(std::clamp(c.shells, 1, 63));
    const float tens = std::clamp(std::round(c.density / 10.0f), 1.0f, 255.0f);
    MeshDraw shell = base;
    shell.shells = true;
    shell.castsShadow = false;
    shell.probed = false;
    shell.instanceCount = static_cast<uint32_t>(shells);
    shell.push.extra[0] = (tens * 64.0f + shells) * 1000.0f + mm;
    shell.push.extra[3] += 65536.0f * std::clamp(std::round(c.clump * 1000.0f), 0.0f, 255.0f);
    shell.push.pbrParams[3] = static_cast<float>(static_cast<uint32_t>(base.push.pbrParams[3]) | mesh_flags::kShell);
    const auto index = static_cast<uint32_t>(lists.meshes.size());
    lists.meshes.push_back(shell);
    lists.opaque.push_back(index);
}

// The node's world bounds (the shadow pass and probe faces cull by them),
// their centre (probe selection) and its view depth (the opaque order),
// relative to nothing but the scene's own frame.
void placeDraw(const SceneFrame& frame, SceneNode* node,
               const std::optional<bromath::AABB3>& bounds, MeshDraw& draw) {
    if (bounds) {
        draw.hasBounds = true;
        draw.bounds = *bounds;
        draw.center = (bounds->min + bounds->max) * 0.5f;
    } else {
        const bromath::Mat4& w = node->worldMatrix();
        draw.center = bromath::Vec3{w.at(0, 3), w.at(1, 3), w.at(2, 3)};
    }
    draw.viewDepth = bromath::vdot(draw.center - frame.view.eye, frame.view.forward());
}

// A node type that puts something in the frame (the layer composites while
// one is shown, even when the camera culls all of it, so the sky stays).
bool drawsContent(const SceneFrame& frame, const SceneNode& node) {
    switch (node.type()) {
    case SceneNode::Type::Mesh:
    case SceneNode::Type::InstancedMesh:
    case SceneNode::Type::GaussianSplat:
    case SceneNode::Type::Particles3D:
    case SceneNode::Type::Decal:
    case SceneNode::Type::VoxelWorld:
        return true;
    case SceneNode::Type::Light:
        return frame.renderer.showLightIcons() || node.hasWorldAnchor();
    default:
        return node.hasWorldAnchor();
    }
}

// A node the camera does not see is in the lists for what else may meet it:
// the shadow views drawn this frame, and the rays. One that none of them can
// is left out, which in a town is most of what stands behind and around one.
class Unmet {
public:
    explicit Unmet(const SceneFrame& frame) : frame_(frame), plan_(frame.renderer.shadowPlan()) {
        // (A probe's faces look every way.)
        for (const SceneNode* n : frame.lists.nodes)
            if (n->type() == SceneNode::Type::ReflectionProbe &&
                static_cast<const ReflectionProbeNode*>(n)->captureRequested())
                off_ = true;
    }

    /// `node` is out of the camera's view, all of it within `box`.
    template <typename Node>
    bool operator()(const Node& node, const bromath::AABB3& box) const {
        if (off_) return false;
        if (frame_.rtActive && (frame_.renderer.raysAsked() || metByRays(box))) return false;
        if (!node.castsShadow()) return true;
        const ShadowMotion motion = frame_.renderer.shadowMotion(node.id());
        for (int v = 0; v < plan_.viewCount; ++v)
            if (shadowCastsInto(plan_.views[v], motion, node.shadowRange()) &&
                bromath::fintersects(plan_.views[v].frustum, box))
                return false;
        return true;
    }

    /// Whether an unmet node is readied all the same this frame: each is once
    /// in a while, so that its mesh, program and textures are there when the
    /// camera turns to it.
    bool readied(uint32_t id) const { return (id + frame_.view.frameIndex) % kReadyEvery == 0; }

private:
    static constexpr uint32_t kReadyEvery = 32;
    static constexpr float kRayNear = 80.0f;    // rays meet whatever is this near (m),
    static constexpr float kRayShare = 0.25f;   // and past it what is this large for how far it is

    bool metByRays(const bromath::AABB3& box) const {
        const bromath::Vec3& eye = frame_.view.eye;
        const bromath::Vec3 closest{std::clamp(eye.x, box.min.x, box.max.x), std::clamp(eye.y, box.min.y, box.max.y),
                                    std::clamp(eye.z, box.min.z, box.max.z)};
        const float away = bromath::vlen(closest - eye);
        return away < kRayNear || bromath::vlen(box.max - box.min) * 0.5f > kRayShare * away;
    }

    const SceneFrame& frame_;
    const ShadowPlan& plan_;
    bool off_ = false;
};

}  // namespace

void buildDrawLists(SceneFrame& frame) {
    SceneDrawLists& lists = frame.lists;
    SceneMeshDrawer& drawer = frame.gpu.meshes;
    CullStats& stats = frame.stats;

    const size_t approxNodes = frame.graph.nodes().size() + 1;
    lists.nodes.reserve(approxNodes);

    // A hidden node hides its subtree; a node off the root is not drawn.
    auto walk = [&](auto& self, SceneNode* n) -> void {
        if (!n || !n->renderVisible()) return;
        lists.nodes.push_back(n);
        for (SceneNode* child : n->children()) self(self, child);
    };
    walk(walk, frame.graph.root());

    lists.meshes.reserve(lists.nodes.size());
    lists.opaque.reserve(lists.nodes.size());
    const bromath::Frustum* frustum = frame.renderer.cullingFrustum();
    const ClearView& clear = frame.renderer.clearView();
    const auto clears = [&](const bool nodeClears, const auto& bounds, MeshDraw& draw) {
        if (!nodeClears || clear.radius <= 0.0f || (bounds && !inClearView(clear, frame.view, *bounds))) return;
        draw.push.pbrParams[3] = static_cast<float>(static_cast<uint32_t>(draw.push.pbrParams[3]) | mesh_flags::kClears);
    };

    const Unmet unmet(frame);
    bool anyLeft = false;
    for (SceneNode* node : lists.nodes) {
        if (drawsContent(frame, *node)) frame.drewContent = true;

        const SceneNode::Type type = node->type();
        if (type == SceneNode::Type::GaussianSplat) {
            auto* splat = static_cast<GaussianSplatNode*>(node);
            if (splat->raytraceProxy() && !splat->proxyMesh().empty()) {
                const GpuMesh* gm = frame.gpu.resources.mesh(
                    splat->id(), 0, splat->proxyMeshGeneration(), splat->proxyMesh());
                if (gm && gm->vertices.buffer != VK_NULL_HANDLE && gm->indices.buffer != VK_NULL_HANDLE &&
                    gm->indexCount > 0) {
                    MeshDraw draw;
                    draw.kind = MeshKind::Static;
                    draw.nodeId = splat->id();
                    draw.vertices = gm->vertices.buffer;
                    draw.geometry = gm->generation;
                    draw.indices = gm->indices.buffer;
                    draw.indexCount = gm->indexCount;
                    draw.vertexCount = gm->vertexCount;
                    draw.raytraceOnly = true;
                    draw.castsShadow = splat->castsShadow();
                    draw.probed = false;
                    const bromath::Mat4 rel = eyeRelative(splat->worldMatrix(), frame.view.eye);
                    std::memcpy(draw.push.model, rel.data, sizeof(draw.push.model));
                    draw.push.baseColor[0] = 1.0f; draw.push.baseColor[1] = 1.0f;
                    draw.push.baseColor[2] = 1.0f; draw.push.baseColor[3] = 1.0f;
                    const uint32_t vcFlag = splat->proxyMesh().hasColors() ? mesh_flags::vertexColor(1) : 0u;
                    draw.push.pbrParams[0] = 0.0f; draw.push.pbrParams[1] = 0.75f;
                    draw.push.pbrParams[2] = 0.0f; draw.push.pbrParams[3] = static_cast<float>(vcFlag);
                    const auto bounds = frame.renderer.nodeWorldBounds(node);
                    placeDraw(frame, node, bounds, draw);
                    lists.meshes.push_back(draw);
                }
            }
            continue;
        }
        if (type != SceneNode::Type::Mesh && type != SceneNode::Type::InstancedMesh) {
            continue;
        }

        if (type == SceneNode::Type::Mesh && static_cast<MeshNode*>(node)->isVolume()) {
            // Over the whole view, so never culled, and drawn by no mesh pass.
            MeshDraw draw;
            if (drawer.prepare(frame, *static_cast<MeshNode*>(node), draw)) lists.volumes.push_back(draw);
            continue;
        }
        const auto bounds = frame.renderer.nodeWorldBounds(node);
        const bool culled = frustum && bounds && !bromath::fintersects(*frustum, *bounds);
        bool overlay = false;
        MeshDraw draw;
        if (type == SceneNode::Type::Mesh) {
            auto* mesh = static_cast<MeshNode*>(node);
            if (culled) {
                stats.meshCulled++;
            } else {
                stats.meshDrawn++;
            }
            const bool left = culled && unmet(*mesh, *bounds);
            anyLeft |= left;
            if (left && !unmet.readied(mesh->id())) continue;
            if (!drawer.prepare(frame, *mesh, draw) || left) continue;
            overlay = mesh->effectiveUnlit();
        } else {
            auto* inst = static_cast<InstancedMeshNode*>(node);
            if (culled) {
                stats.instancedCulled++;
            } else {
                stats.instancedDrawn++;
            }
            const bool left = culled && unmet(*inst, *bounds);
            anyLeft |= left;
            if (left && !unmet.readied(inst->id())) continue;
            if (inst->hasLods()) {
                thread_local std::vector<MeshDraw> lodDraws;
                lodDraws.clear();
                drawer.prepareLods(frame, *inst, lodDraws);
                if (left) continue;
                for (MeshDraw& ld : lodDraws) {
                    // (A level kept for its shadows alone is culled already.)
                    ld.cameraCulled |= culled;
                    ld.order = node->drawOrder();
                    clears(inst->clears(), bounds, ld);
                    placeDraw(frame, node, bounds, ld);
                    const auto index = static_cast<uint32_t>(lists.meshes.size());
                    lists.meshes.push_back(ld);
                    if (ld.cameraCulled || ld.shadowOnly) continue;
                    (ld.translucent ? lists.translucent : lists.opaque).push_back(index);
                }
                continue;
            }
            if (!drawer.prepare(frame, *inst, draw) || left) continue;
        }

        const bool restless = frame.temporal && draw.translucent &&
                              (type == SceneNode::Type::Mesh ? static_cast<MeshNode*>(node)->restless()
                                                             : static_cast<InstancedMeshNode*>(node)->restless());
        if (restless) {
            draw.push.pbrParams[3] = static_cast<float>(static_cast<uint32_t>(draw.push.pbrParams[3]) |
                                                        mesh_flags::kRestless);
        }
        if (type == SceneNode::Type::Mesh && static_cast<MeshNode*>(node)->flesh()) {
            draw.push.pbrParams[3] = static_cast<float>(static_cast<uint32_t>(draw.push.pbrParams[3]) |
                                                        mesh_flags::kFlesh);
        }
        if (type == SceneNode::Type::Mesh && !draw.translucent && !static_cast<MeshNode*>(node)->brushed()) {
            draw.push.pbrParams[3] = static_cast<float>(static_cast<uint32_t>(draw.push.pbrParams[3]) |
                                                        mesh_flags::kUnbrushed);
        }
        clears(type == SceneNode::Type::Mesh ? static_cast<MeshNode*>(node)->clears()
                                             : static_cast<InstancedMeshNode*>(node)->clears(), bounds, draw);
        draw.cameraCulled = culled;
        draw.order = node->drawOrder();
        placeDraw(frame, node, bounds, draw);
        const auto index = static_cast<uint32_t>(lists.meshes.size());
        lists.meshes.push_back(draw);
        if (culled || draw.shadowOnly || draw.raytraceOnly) continue;
        const bool fleeting = frame.temporal && (type == SceneNode::Type::Mesh ? static_cast<MeshNode*>(node)->fleeting()
                                                     : static_cast<InstancedMeshNode*>(node)->fleeting());
        (overlay ? lists.overlay : !draw.translucent ? lists.opaque : fleeting ? lists.fleeting : lists.translucent)
            .push_back(index);
        if (type == SceneNode::Type::Mesh && draw.kind == MeshKind::Skinned && !draw.translucent && !overlay)
            addShells(frame, *static_cast<MeshNode*>(node), draw, lists);
    }

    frame.renderer.noteRayWorldShort(anyLeft);

    // Near and solid first (MeshDraw::order, then nearest first within an
    // order), so what is behind it fails the early depth test rather than
    // shading and being overdrawn. (Within an order the scene's own order was
    // kept: a world that remade its near meshes as the eye moved drew them
    // after everything behind them, and its opaque passes shaded three times
    // over.)
    std::stable_sort(lists.opaque.begin(), lists.opaque.end(), [&](uint32_t a, uint32_t b) {
        const MeshDraw& da = lists.meshes[a];
        const MeshDraw& db = lists.meshes[b];
        if (da.order != db.order) return da.order < db.order;
        return da.viewDepth < db.viewDepth;
    });
}

}  // namespace bro::scene::vk
