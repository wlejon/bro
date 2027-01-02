#include "scene/scene_renderer.h"
#include "scene/depth_policy.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/skinned_mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_vk_bridge.h"

#include <algorithm>
#include <cmath>

namespace bro::scene {

using bromath::Mat4;
using bromath::Vec3;

// ---------------------------------------------------------------------------
// The shadow planner (see scene_renderer.h and world/shadow_pages.h).
// ---------------------------------------------------------------------------

ShadowMotion SceneRenderer::shadowMotion(uint32_t nodeId) const {
    const auto it = shadowMotion_.find(nodeId);
    return it == shadowMotion_.end() ? ShadowMotion::Still : it->second;
}

bromath::AABB3 SceneRenderer::seenBounds(float reach) const {
    // The view frustum's corners (out to the shadow's reach), in world space.
    const float zNear = graph_.cameraNearZ_;
    float zFar = graph_.cameraFarZ_;
    if (reach > 0.0f) zFar = std::min(zFar, std::max(reach, zNear));
    const Mat4 invView = bromath::minverse(graph_.viewMatrix_);
    bromath::AABB3 box = bromath::aempty3();
    for (int c = 0; c < 8; ++c) {
        const float z = (c & 4) ? zFar : zNear;
        float x, y;
        if (graph_.cameraIsPerspective_) {
            const float h = z * std::tan(graph_.cameraFovY_ * 0.5f);
            x = ((c & 1) ? h : -h) * graph_.cameraAspect_;
            y = (c & 2) ? h : -h;
        } else {
            x = (c & 1) ? graph_.cameraOrthoR_ : graph_.cameraOrthoL_;
            y = (c & 2) ? graph_.cameraOrthoT_ : graph_.cameraOrthoB_;
        }
        const Vec3 p{invView.at(0, 0) * x + invView.at(0, 1) * y - invView.at(0, 2) * z + invView.at(0, 3),
                     invView.at(1, 0) * x + invView.at(1, 1) * y - invView.at(1, 2) * z + invView.at(1, 3),
                     invView.at(2, 0) * x + invView.at(2, 1) * y - invView.at(2, 2) * z + invView.at(2, 3)};
        box = bromath::amerge(box, bromath::AABB3{p, p});
    }
    return box;
}

void SceneRenderer::gatherShadowCasters(bromath::AABB3& casterBounds, bromath::AABB3& depthBounds) {
    ShadowPages& pages = shadowPages_;
    // Vegetation sways whenever the wind field moves at all; a wind-masked
    // mesh bends under the wind.
    const bool swaying = !windFieldCalm(windField());
    const bool windy = windStrength_ > 0.0f;
    shadowCasterStates_.begin();
    voxelCasterStates_.begin();
    casterBounds = bromath::aempty3();
    depthBounds = bromath::aempty3();

    // A caster of the near range is in no cached page of the sun's, so it
    // has no state to keep: drawn into the swaying map wherever it is, its
    // coming, going and changing redraw nothing.
    auto nearCaster = [&](uint32_t id, const bromath::AABB3&) { shadowMotion_[id] = ShadowMotion::Swaying; };
    auto walk = [&](auto&& self, SceneNode* n) -> void {
        if (!n || !n->renderVisible()) return;
        if (n->type() == SceneNode::Type::Mesh) {
            auto* m = static_cast<MeshNode*>(n);
            // Unlit meshes never cast (a custom shader suppresses unlit).
            const bool casts = m->castsShadow() && !m->effectiveUnlit();
            if (casts && m->hasDrawableMesh()) {
                if (const auto wb = nodeWorldBounds(m); wb && m->shadowRange() == ShadowRange::Near) {
                    nearCaster(m->id(), *wb);
                    casterBounds = bromath::amerge(casterBounds, *wb);
                    depthBounds = bromath::amerge(depthBounds, *nodeWorldBounds(m, false));
                } else if (wb) {
                    auto* sm = m->asSkinnedMesh();
                    const bool skinned = sm && sm->skinReady();
                    // A custom vertex chunk or GPU-streamed vertex buffer displaces
                    // with no generation signal, unless the node says it holds still.
                    const bool chunk = m->hasCustomShader() && m->customShader()->hasVertexPos && !m->hookStill();
                    const bool gpuVb = m->externalVertexBuffer() != nullptr && !m->hookStill();
                    const bool sways = (m->vegetationHeight() > 0.0f && swaying) ||
                                       (m->vegetationHeight() <= 0.0f && windy && m->windMask() > 0.0f);
                    const bool moving = shadowCasterStates_.caster(m->id(), m->changeGeneration(), m->editGeneration(), *wb,
                                                                   skinned || chunk || gpuVb, pages, sways, m->editBoxes());
                    m->clearEditBoxes();
                    if (moving) shadowMotion_[m->id()] = ShadowMotion::Moving;
                    else if (shadowCasterStates_.settling(m->id())) shadowMotion_[m->id()] = ShadowMotion::Settling;
                    else if (sways) shadowMotion_[m->id()] = ShadowMotion::Swaying;
                    casterBounds = bromath::amerge(casterBounds, *wb);
                    depthBounds = bromath::amerge(depthBounds, *nodeWorldBounds(m, false));
                }
            }
        } else if (n->type() == SceneNode::Type::InstancedMesh) {
            auto* m = static_cast<InstancedMeshNode*>(n);
            // Branch tubes, swaying scatter leaves, and instanced meshes (single or multi-LOD).
            const bool procedural = (m->isTube() && m->tubeSegCount() > 0) ||
                                    (m->isScatter() && m->hasVegetation() && m->scatterSegCount() > 0);
            bool anyLodCasts = false;
            if (m->hasLods()) {
                for (const auto& lod : m->lods()) {
                    const bool lodUnlit = m->unlit() && !lod.customShader && !m->customShader();
                    if (!lod.mesh.empty() && lod.castsShadow && !lodUnlit) {
                        anyLodCasts = true;
                        break;
                    }
                }
            }
            const bool casts =
                m->castsShadow() &&
                (procedural || (m->instanceCount() > 0 &&
                                ((!m->effectiveUnlit() && !m->mesh().empty()) || anyLodCasts)));
            if (casts) {
                if (const auto wb = nodeWorldBounds(m); wb && m->shadowRange() == ShadowRange::Near) {
                    nearCaster(m->id(), *wb);
                    casterBounds = bromath::amerge(casterBounds, *wb);
                    depthBounds = bromath::amerge(depthBounds, *nodeWorldBounds(m, false));
                } else if (wb) {
                    const CustomShaderState* cs = m->customShader();
                    bool hasDisplacingHook = (cs && cs->hasVertexPos && !m->hookStill());
                    if (!hasDisplacingHook && !m->hookStill() && m->hasLods()) {
                        for (const auto& lod : m->lods()) {
                            if (lod.customShader && lod.customShader->hasVertexPos) {
                                hasDisplacingHook = true;
                                break;
                            }
                        }
                    }
                    // A custom vertex chunk displaces, and a GPU count or live GPU
                    // instance rows buffer changes what is drawn, with no generation signal.
                    const bool chunk = hasDisplacingHook || m->instanceCountBuffer() != nullptr ||
                                       (m->instanceRowsBuffer() != nullptr && !m->hookStill());
                    const bool sways = swaying && m->hasVegetation();
                    // A few instances moving far apart (fish along a stream)
                    // touch what each does, not all between them.
                    m->worldInstanceBoxes(m->cullMargin(), kCasterParts, casterParts_);
                    const bool moving =
                        shadowCasterStates_.caster(m->id(), m->changeGeneration(), m->editGeneration(), *wb, chunk, pages, sways,
                                                   m->editBoxes(), casterParts_);
                    m->clearEditBoxes();
                    if (moving) shadowMotion_[m->id()] = ShadowMotion::Moving;
                    else if (shadowCasterStates_.settling(m->id())) shadowMotion_[m->id()] = ShadowMotion::Settling;
                    else if (sways) shadowMotion_[m->id()] = ShadowMotion::Swaying;
                    casterBounds = bromath::amerge(casterBounds, *wb);
                    depthBounds = bromath::amerge(depthBounds, *nodeWorldBounds(m, false));
                }
            }
        } else if (n->type() == SceneNode::Type::VoxelWorld) {
            // Each casting region is a caster that holds still: its change
            // redraws the pages its old and new content touch.
            auto* vw = static_cast<VoxelWorldNode*>(n);
            for (const VoxelRegion& reg : vw->regions()) {
                constexpr uint32_t casts = kVoxelRegionEnabled | kVoxelRegionCastShadow;
                if ((reg.flags & casts) != casts || reg.rootNode == bromesh::kDagNullNode) continue;
                const auto wb = reg.contentWorldBounds();
                if (!wb) continue;
                voxelCasterStates_.still(reg.id ^ (vw->id() * 0x9E3779B1u), reg.generation, *wb, pages);
                casterBounds = bromath::amerge(casterBounds, *wb);
                depthBounds = bromath::amerge(depthBounds, *wb);
            }
        }
        for (auto* c : n->children()) self(self, c);
    };
    walk(walk, graph_.root_.get());
    shadowCasterStates_.end(pages);
    voxelCasterStates_.end(pages);
}

void SceneRenderer::prepareShadows(const std::vector<LightNode*>& lights) {
    ShadowPages& pages = shadowPages_;
    ShadowPlan& plan = shadowPlan_;
    plan.pcfTaps = shadowPCFTaps();
    pages.setLeastBias(qualityOverride().shadowCoarser);
    pages.setThrift(qualityOverride().shadowThrift);
    // A pixel's footprint on the target the frame renders at (as the paging
    // takes it: coarser while the pool is short).
    const float rows = static_cast<float>(std::max(targetHeight(), 1)) / pages.footprintScale();
    plan.pixelAngle = graph_.cameraIsPerspective_ ? 2.0f * std::tan(graph_.cameraFovY_ * 0.5f) / rows : 0.0f;
    plan.orthoPixel = graph_.cameraIsPerspective_ ? 0.0f : (graph_.cameraOrthoT_ - graph_.cameraOrthoB_) / rows;
    shadowMotion_.clear();
    graph_.rebaseOrigins();
    const Vec3 eye = graph_.cameraEye_;
    pages.beginFrame(eye, graph_.cameraOrigin_);

    bool anyLight = false;
    for (auto* L : lights) anyLight = anyLight || (L && L->castsShadow());
    bromath::AABB3 casterBounds = bromath::aempty3(), depthBounds = bromath::aempty3();
    if (anyLight) {
        gatherShadowCasters(casterBounds, depthBounds);
    } else {
        // Nothing casts: the pages go with their lights (endLights), and the
        // casters are met anew when a light casts again.
        shadowCasterStates_.clear();
        voxelCasterStates_.clear();
    }

    // The lights: the first shadowed directional light is the sun (its
    // clipmap); spots and point lights get their maps while there is room.
    // Positions are relative to the eye in relViewProj (what the GPU draws
    // and samples with), absolute in viewProj (culling).
    bool haveSun = false;
    float sunReach = 0.0f;
    for (int i = 0; i < static_cast<int>(lights.size()) && i < ShadowPlan::kMaxLights && anyLight; ++i) {
        LightNode* L = lights[i];
        if (!L || !L->castsShadow()) continue;
        Vec3 d = L->direction();
        const float dlen = bromath::vlen(d);
        if (L->kind() != LightNode::Kind::Point && dlen < 1e-6f) continue;
        if (dlen > 0.0f) d = d * (1.0f / dlen);

        if (L->kind() == LightNode::Kind::Directional) {
            if (haveSun) continue;
            haveSun = true;
            ShadowSun sun;
            sun.lightId = L->id();
            sun.lightIndex = i;
            sun.direction = d;
            sun.casters = casterBounds;
            sun.depthCasters = depthBounds;
            sun.bias = L->shadowBias();
            sun.normalBias = L->shadowNormalBias();
            sun.reach = L->shadowDistance();
            sunReach = sun.reach;
            pages.setSun(sun);
            continue;
        }
        // A lamp that is out has no shadows to keep: its pages go, and are
        // drawn anew when it is lit.
        const Vec3& tint = L->color();
        if (L->intensity() <= 0.0f || std::max(tint.x, std::max(tint.y, tint.z)) <= 0.0f) continue;
        const Mat4& M = L->worldMatrix();
        const Vec3 pos =Vec3{M.at(0, 3), M.at(1, 3), M.at(2, 3)};
        const Vec3 rel = pos - eye;
        const float far = std::max(L->range(), 0.5f);
        ShadowLocal local;
        local.lightId = L->id();
        local.lightIndex = i;
        float basisUnused[3][3];
        L->worldTransformD(graph_.cameraOrigin_, local.worldPos, basisUnused);
        local.hasWorldPos = true;
        local.bias = L->shadowBias();
        local.normalBias = L->shadowNormalBias();
        local.zFar = far;
        // The finest mip is SP_LOCAL pages of SP_PAGE texels across.
        constexpr float kSide = static_cast<float>(SP_LOCAL * SP_PAGE);
        if (L->kind() == LightNode::Kind::Spot) {
            // The cone: FOV twice the outer angle (capped below 180 degrees).
            const Vec3 up = std::abs(d.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
            const float fov = std::min(2.0f * std::max(L->outerAngle(), 0.05f), 3.10f);
            local.zNear = std::max(0.1f, far * 0.005f);
            const Mat4 proj = makePerspectiveZeroToOne(fov, 1.0f, local.zNear, far);
            local.faces = 1;
            local.viewProj[0] = bromath::mmul(proj, bromath::mlookAt(pos, pos + d, up));
            local.relViewProj[0] = bromath::mmul(proj, bromath::mlookAt(rel, rel + d, up));
            local.rotProj[0] = bromath::mmul(proj, bromath::mlookAt({0.0f, 0.0f, 0.0f}, d, up));
            local.texelPerMetre = 2.0f * std::tan(fov * 0.5f) / kSide;
        } else {
            // Six cube faces (the D3D / GL order), a little over 90 degrees
            // so the faces overlap at their seams.
            local.zNear = std::max(0.05f, far * 0.005f);
            const Mat4 proj = makePerspectiveZeroToOne(1.5708f, 1.0f, local.zNear, far);
            static const Vec3 kForward[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            static const Vec3 kUp[6] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
            local.faces = 6;
            for (int f = 0; f < 6; ++f) {
                local.viewProj[f] = bromath::mmul(proj, bromath::mlookAt(pos, pos + kForward[f], kUp[f]));
                local.relViewProj[f] = bromath::mmul(proj, bromath::mlookAt(rel, rel + kForward[f], kUp[f]));
                local.rotProj[f] = bromath::mmul(proj, bromath::mlookAt({0.0f, 0.0f, 0.0f}, kForward[f], kUp[f]));
            }
            local.texelPerMetre = 2.0f / kSide;
        }
        pages.addLocal(local);
    }
    pages.endLights();
    pages.setSeen(anyLight ? seenBounds(sunReach) : bromath::aempty3());

    // What the marking passes read back since the last frame, then the plan.
    if (vkBridge_) vkBridge_->shadowRequests(pages);
    pages.plan(plan);
    // Whether anything casts into the swaying map this frame: only then do
    // the sway level and finer lack a shadow outside it.
    plan.swaying = false;
    for (const auto& [id, motion] : shadowMotion_)
        if (motion == ShadowMotion::Swaying) {
            plan.swaying = true;
            break;
        }

    const ShadowPagesStats& s = pages.stats();
    cullStats_.shadowPagesNeeded = static_cast<int>(s.needed);
    cullStats_.shadowPagesResident = static_cast<int>(s.resident);
    cullStats_.shadowPagesDrawn = static_cast<int>(s.drawn);
    cullStats_.shadowPagesWanted = static_cast<int>(s.wanted);
    cullStats_.shadowPagesEvicted = static_cast<int>(s.evicted);
    cullStats_.shadowPagesBuilding = static_cast<int>(s.building);
    cullStats_.shadowViews = static_cast<int>(s.views);
    cullStats_.shadowLightsLeftOut = static_cast<int>(s.leftOut);
    cullStats_.shadowFootprintBias = static_cast<int>(std::lround(std::log2(pages.footprintScale())));
    cullStats_.shadowRedrawn = shadowCasterStates_.redrawn();
    cullStats_.shadowMoving.clear();
    for (const auto& [id, motion] : shadowMotion_) {
        if (motion == ShadowMotion::Moving) cullStats_.shadowMoving.push_back(id);
    }
}

}  // namespace bro::scene
