// What a SceneGraph's render was drawn from, for SceneStillness: a hash of it,
// and whether anything in it moves by itself or cannot be followed.
#include "scene/scene_graph.h"
#include "scene/ai_world_ticker.h"
#include "scene/clip_player.h"
#include "scene/quality_override.h"
#include "scene/texture_source.h"
#include "scene/tween.h"
#include "scene/nodes/html_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/light_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/particle_node.h"
#include "scene/nodes/particles3d_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/nodes/sprite_node.h"
#include "scene/world/wind_field.h"

#include <cmath>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace bro::scene {

namespace {

struct Hash {
    uint64_t h = 1469598103934665603ull;
    void word(uint64_t v) { h = (h ^ v) * 1099511628211ull, h ^= h >> 29; }
    template <typename T>
    void bits(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto* p = reinterpret_cast<const unsigned char*>(&v);
        for (size_t i = 0; i < sizeof(T); i += 8) {
            uint64_t w = 0;
            std::memcpy(&w, p + i, sizeof(T) - i < 8 ? sizeof(T) - i : 8);
            word(w);
        }
    }
};

/// Whether `n` may look different in the next render with nothing done to it,
/// or be changed where its changeGeneration does not tell. `calm`: the wind
/// field is still.
bool movesByItself(const SceneNode& n, bool calm) {
    using Type = SceneNode::Type;
    switch (n.type()) {
    case Type::Base:
    case Type::Shape:
    case Type::Camera:
    case Type::Decal:
    case Type::InteriorVolume:
        return false;
    case Type::Sprite: return static_cast<const SpriteNode&>(n).isPlaying();
    case Type::Html: return static_cast<const HtmlNode&>(n).isHtmlDirty();
    case Type::Light: return static_cast<const LightNode&>(n).cover().buffer != nullptr;
    case Type::ReflectionProbe: {
        const auto& p = static_cast<const ReflectionProbeNode&>(n);
        return p.captureRequested() || p.captureUnderWay();
    }
    case Type::Particles: {
        const auto& p = static_cast<const ParticleNode&>(n);
        return p.isPlaying() || p.liveCount() > 0;
    }
    case Type::Particles3D: {
        const auto& p = static_cast<const Particles3DNode&>(n);
        return p.isPlaying() || p.liveCount() > 0;
    }
    case Type::Mesh: {
        const auto& m = static_cast<const MeshNode&>(n);
        return m.hasCustomShader() || m.isVolume() || m.externalVertexBuffer() || m.hasExternalBaseColorTexture() ||
               const_cast<MeshNode&>(m).asSkinnedMesh() || (!calm && m.vegetationHeight() > 0.0f);
    }
    case Type::InstancedMesh: {
        const auto& m = static_cast<const InstancedMeshNode&>(n);
        return m.hasCustomShader() || m.instanceRowsBuffer() || m.instanceCountBuffer() || m.instanceCullSpheres() ||
               (!calm && m.hasVegetation());
    }
    case Type::GaussianSplat:
    case Type::VoxelWorld:
        return true;
    }
    return true;
}

/// The nodes that draw, into `hash`; false once one moves by itself.
bool hashNodes(const SceneNode& n, bool calm, Hash& hash) {
    hash.word(n.id());
    if (!n.renderVisible()) return true;
    if (movesByItself(n, calm)) return false;
    hash.word(n.changeGeneration());
    hash.word(n.editGeneration());
    for (const SceneNode* c : n.children())
        if (!hashNodes(*c, calm, hash)) return false;
    return true;
}

}  // namespace

void SceneGraph::noteStillness() {
    const bool playing = [&] {
        for (const auto& [id, t] : tweens_)
            if (t->isRunning() && !t->isPaused()) return true;
        for (const auto& [id, p] : clipPlayers_)
            if (p->playing()) return true;
        return false;
    }();
    const bool calm = windFieldCalm(renderer_.windField());
    bool moves = playing || renderer_.windStrength() > 0.0f;

    // The script's reach first: a scene it reaches every frame is not walked.
    Hash hash;
    hash.word(liveToken_->reached);
    if (liveToken_->reached != reachedAtRender_) moves = true;
    reachedAtRender_ = liveToken_->reached;

    if (!moves) {
        // Eye adaptation goes on by itself until the exposure is at its meter.
        const CullStats& s = renderer_.cullStats();
        if (renderer_.exposureSettings().mode == ExposureSettings::Mode::Auto &&
            std::fabs(s.exposureEv - s.meteredEv) > 0.02f)
            moves = true;
        std::vector<std::string> pending;
        renderer_.pendingWork(pending);
        if (!pending.empty()) moves = true;
    }
    if (!moves) {
        hash.bits(viewMatrix_);
        hash.bits(projectionMatrix_);
        hash.bits(cameraOrigin_);
        hash.word(static_cast<uint64_t>(renderer_.targetWidth()) << 32 | static_cast<uint32_t>(renderer_.targetHeight()));
        hash.word(renderer_.hdrOutput());
        hash.word(qualityOverrideGeneration());
        hash.word(latestResourceGeneration());
        if (!hashNodes(*root_, calm, hash)) moves = true;
    }
    if (!moves) {
        // The engine's gizmo handles, coloured under the pointer.
        for (const MeshNode* g : gizmoMeshes()) {
            if (!g) continue;
            hash.word(g->id());
            hash.word(g->changeGeneration());
            for (int i = 0; i < 4; ++i) hash.bits(g->color()[i]);
            for (int i = 0; i < 3; ++i) hash.bits(g->emissiveColor()[i]);
            hash.bits(g->emissive());
        }
    }
    stillness_.note(hash.h, moves);
}

}  // namespace bro::scene
