#include "engine/scene_audio_sync.h"
#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"

#include <broaudio/engine.h>
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include <bromath/mat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace bro::engine {

namespace {

bool isDescendantOf(const scene::SceneNode* node, uint32_t ancestorId) {
    for (const scene::SceneNode* cur = node ? node->parent() : nullptr; cur != nullptr; cur = cur->parent()) {
        if (cur->id() == ancestorId) return true;
    }
    return false;
}

bool raycastOcclusionNode(scene::SceneNode* node, uint32_t emitterNodeId,
                         const bromath::Vec3& eye, const bromath::Vec3& dir, float dist) {
    if (!node) return false;
    if (node->id() == emitterNodeId) return false;

    if (node->type() == scene::SceneNode::Type::Mesh) {
        auto* meshNode = static_cast<scene::MeshNode*>(node);
        if (meshNode->id() != emitterNodeId && !isDescendantOf(meshNode, emitterNodeId)) {
            if (meshNode->drawMode() == scene::MeshNode::DrawMode::Triangles &&
                !meshNode->mesh().positions.empty()) {
                bromath::Mat4 inv = bromath::minverse(meshNode->worldMatrix());
                bromath::Vec3 localO = bromath::mtransformPoint(inv, eye);
                bromath::Vec3 localD = bromath::mtransformDir(inv, dir);
                float localDirLen = bromath::vlen(localD);
                if (localDirLen > 1e-4f) {
                    localD = localD * (1.0f / localDirLen);
                }
                float localMaxDist = dist * localDirLen;
                if (meshNode->bvh().raycastTest(meshNode->mesh(), &localO.x, &localD.x, localMaxDist)) {
                    return true;
                }
            }
        }
    } else if (node->type() == scene::SceneNode::Type::VoxelWorld && node->visible()) {
        auto* vw = static_cast<scene::VoxelWorldNode*>(node);
        scene::VoxelWorldNode::VoxelRayHit vh;
        if (vw->raycast(eye, dir, dist, vh)) {
            return true;
        }
    }

    for (auto* child : node->children()) {
        if (raycastOcclusionNode(child, emitterNodeId, eye, dir, dist)) {
            return true;
        }
    }
    return false;
}

} // namespace

void SceneAudioSync::pushPosition(const EmitterEntry& e, const bromath::Vec3& p) {
    if (e.isVoice) engine_->setVoiceSpatialPosition(e.handle, p.x, p.y, p.z);
    else           engine_->setPlaybackSpatialPosition(e.handle, p.x, p.y, p.z);
}

void SceneAudioSync::pushVelocity(const EmitterEntry& e, const bromath::Vec3& v) {
    if (e.isVoice) engine_->setVoiceSpatialVelocity(e.handle, v.x, v.y, v.z);
    else           engine_->setPlaybackSpatialVelocity(e.handle, v.x, v.y, v.z);
}

void SceneAudioSync::pushOcclusion(const EmitterEntry& e, float occ) {
    if (e.isVoice) engine_->setVoiceSpatialOcclusion(e.handle, occ);
    else           engine_->setPlaybackSpatialOcclusion(e.handle, occ);
}

void SceneAudioSync::removeEmitterForNode(uint32_t nodeId) {
    for (size_t i = 0; i < emitters_.size(); ++i) {
        if (emitters_[i].nodeId == nodeId) {
            emitters_.erase(emitters_.begin() + i);
            return;
        }
    }
}

void SceneAudioSync::install(broaudio::Engine* engine) {
    engine_ = engine;
    emitters_.clear();
    listeners_.clear();
    acousticsScene_.reset();
}

void SceneAudioSync::setWorldAudio(WorldAudio* worldAudio) {
    worldAudio_ = worldAudio;
}

void SceneAudioSync::shutdown() {
    engine_ = nullptr;
    worldAudio_ = nullptr;
    emitters_.clear();
    listeners_.clear();
    acousticsScene_.reset();
}

void SceneAudioSync::sync(float dtSec) {
    if (!engine_) return;

    bromath::Vec3 activeEye{};
    bool hasActiveListener = false;

    for (size_t i = 0; i < listeners_.size();) {
        ListenerEntry& l = listeners_[i];
        auto t = l.token.lock();
        scene::SceneGraph* g = t ? t->graph : nullptr;
        if (!g) {
            listeners_.erase(listeners_.begin() + i);
            continue;
        }
        const bromath::Mat4& V = g->viewMatrix();
        bromath::Vec3 up { V.at(1, 0),  V.at(1, 1),  V.at(1, 2)};
        bromath::Vec3 fwd{-V.at(2, 0), -V.at(2, 1), -V.at(2, 2)};
        bromath::Vec3 eye = g->cameraEye();
        engine_->setListenerPosition(eye.x, eye.y, eye.z);
        engine_->setListenerOrientation(fwd.x, fwd.y, fwd.z, up.x, up.y, up.z);
        float vel[3] = {0, 0, 0};
        if (dtSec > 1e-6f) {
            if (l.hasPrev) {
                float inv = 1.0f / dtSec;
                vel[0] = (eye.x - l.prevEye.x) * inv;
                vel[1] = (eye.y - l.prevEye.y) * inv;
                vel[2] = (eye.z - l.prevEye.z) * inv;
                engine_->setListenerVelocity(vel[0], vel[1], vel[2]);
            }
            l.prevEye = eye;
            l.hasPrev = true;
        }
        if (worldAudio_) {
            const float ep[3] = {eye.x, eye.y, eye.z};
            const float fp[3] = {fwd.x, fwd.y, fwd.z};
            const float upv[3] = {up.x, up.y, up.z};
            worldAudio_->setListenerPose(ep, fp, upv, vel);
        }
        if (!hasActiveListener) {
            activeEye = eye;
            hasActiveListener = true;
        }
        ++i;
    }

    for (size_t i = 0; i < emitters_.size();) {
        EmitterEntry& e = emitters_[i];
        auto t = e.token.lock();
        scene::SceneGraph* g = t ? t->graph : nullptr;
        scene::SceneNode* n = g ? g->resolveNode(e.nodeId) : nullptr;
        if (!n) {
            emitters_.erase(emitters_.begin() + i);
            continue;
        }
        bromath::Vec3 wp = n->localToWorld({0.0f, 0.0f, 0.0f});
        pushPosition(e, wp);
        if (dtSec > 1e-6f) {
            if (e.hasPrev) {
                float inv = 1.0f / dtSec;
                pushVelocity(e, {(wp.x - e.prevPos.x) * inv,
                                 (wp.y - e.prevPos.y) * inv,
                                 (wp.z - e.prevPos.z) * inv});
            }
            e.prevPos = wp;
            e.hasPrev = true;
        }

        // When WorldAcoustics is active, spatial playbacks receive full 4-ray aperture
        // occlusion, Kurze-Anderson diffraction, bounce-validated early reflections, and
        // dynamic room reverb from WorldAcoustics::tick(). Fall back to the single-ray
        // check only for raw voices or when WorldAcoustics is disabled.
        const bool handledByAcoustics =
            !e.isVoice && worldAudio_ && worldAudio_->acoustics().config().enabled;
        if (!handledByAcoustics) {
            float targetOcclusion = 0.0f;
            if (hasActiveListener && g) {
                const bromath::Vec3& eye = activeEye;
                float dist = bromath::vlen(wp - eye);
                if (dist > 0.01f) {
                    bromath::Vec3 dir = {(wp.x - eye.x) / dist, (wp.y - eye.y) / dist, (wp.z - eye.z) / dist};
                    if (g->root() && raycastOcclusionNode(g->root(), e.nodeId, eye, dir, dist)) {
                        targetOcclusion = 0.85f;
                    }
                }
            }
            float rate = std::clamp(dtSec * 12.0f, 0.0f, 1.0f);
            e.currentOcclusion += (targetOcclusion - e.currentOcclusion) * rate;
            pushOcclusion(e, e.currentOcclusion);
        }

        ++i;
    }
}

void SceneAudioSync::attachAudioEmitter(std::weak_ptr<scene::SceneGraph::LivenessToken> token,
                                        scene::SceneNode* node, int handle, bool isVoice) {
    if (!node || !engine_ || handle < 0) return;

    removeEmitterForNode(node->id());

    if (isVoice) engine_->setVoiceSpatialEnabled(handle, true);
    else         engine_->setPlaybackSpatialEnabled(handle, true);

    EmitterEntry e;
    e.token = token;
    e.nodeId = node->id();
    e.handle = handle;
    e.isVoice = isVoice;
    e.currentOcclusion = 0.0f;
    bromath::Vec3 wp = node->localToWorld({0.0f, 0.0f, 0.0f});
    pushPosition(e, wp);
    pushOcclusion(e, 0.0f);
    e.prevPos = wp;
    e.hasPrev = true;
    emitters_.push_back(e);
}

void SceneAudioSync::detachAudioEmitter(uint32_t nodeId) {
    removeEmitterForNode(nodeId);
}

void SceneAudioSync::bindAudioListenerToCamera(std::weak_ptr<scene::SceneGraph::LivenessToken> token,
                                              scene::SceneGraph* graph, bool enable) {
    if (!graph || !engine_) return;

    for (size_t i = 0; i < listeners_.size(); ++i) {
        auto t = listeners_[i].token.lock();
        if (t && t->graph == graph) {
            if (!enable) listeners_.erase(listeners_.begin() + i);
            return;
        }
    }
    if (enable) {
        ListenerEntry l;
        l.token = token;
        listeners_.push_back(l);
    }
}

void SceneAudioSync::setAcousticsScene(std::weak_ptr<scene::SceneGraph::LivenessToken> token) {
    acousticsScene_ = std::move(token);
}

void SceneAudioSync::clearAcousticsScene() {
    acousticsScene_.reset();
}

scene::SceneGraph* SceneAudioSync::activeSceneGraph() const {
    if (auto t = acousticsScene_.lock(); t && t->graph) return t->graph;
    for (const auto& l : listeners_) {
        if (auto t = l.token.lock(); t && t->graph) return t->graph;
    }
    return nullptr;
}

bool SceneAudioSync::isPlaybackAttached(int handle) const {
    for (const auto& e : emitters_) {
        if (!e.isVoice && e.handle == handle) return true;
    }
    return false;
}

} // namespace bro::engine
