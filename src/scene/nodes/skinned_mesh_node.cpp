#include "scene/nodes/skinned_mesh_node.h"
#include "scene/animation_player.h"
#include "scene/creature/creature_rig.h"
#include "util/log.h"

#include <cmath>
#include <cstring>

namespace bro::scene {

struct SkinnedMeshNode::Posed {
    const bromesh::MeshData* source = nullptr;
    uint64_t geometry = 0, skin = 0, pose = 0;
    bromesh::MeshData mesh;   // positions, normals, uvs and indices
    bromath::AABB3 bounds = bromath::aempty3();
    bromesh::MeshBVH bvh;
    bool bvhMade = false;
};

SkinnedMeshNode::SkinnedMeshNode(const std::string& name) : MeshNode(name) {
    setClears(false);   // (somebody, not something in the way)
}

SkinnedMeshNode::~SkinnedMeshNode() {
    if (alive_) *alive_ = false;
}

AnimationPlayer& SkinnedMeshNode::ensurePlayer() {
    if (!player_) player_ = std::make_unique<AnimationPlayer>(*this);
    return *player_;
}

void SkinnedMeshNode::setCreature(std::unique_ptr<creature::CreatureRig> rig) {
    creature_ = std::move(rig);
}

void SkinnedMeshNode::onTick(float dtSec) {
    const std::shared_ptr<bool> alive = alive_;
    if (creature_) {
        if (creatureAuto_) creature_->step(dtSec);
    } else if (player_) {
        player_->tick(dtSec);
    }
    if (!*alive) return;
    if (glideOver_ > 0.0f && dtSec > 0.0f) glide(dtSec);
}

bool SkinnedMeshNode::setSkin(const bromesh::SkinData& skin) {
    weights_.clear();
    joints_.clear();
    palette_.clear();
    boneCount_ = 0;
    everPosed_ = false;
    glideOver_ = 0.0f;
    skinGeneration_ = nextResourceGeneration();
    ++poseGeneration_;

    size_t bones = skin.boneCount;
    if (bones == 0 && !skin.inverseBindMatrices.empty())
        bones = skin.inverseBindMatrices.size() / 16;
    if (bones == 0 || bones > (size_t)kMaxBones) {
        LOG_WARN("SkinnedMeshNode::setSkin: bad bone count %zu (cap %d)",
                 bones, kMaxBones);
        return false;
    }
    if (skin.boneWeights.empty() ||
        skin.boneWeights.size() != skin.boneIndices.size() ||
        skin.boneWeights.size() % 4 != 0) {
        LOG_WARN("SkinnedMeshNode::setSkin: weight/index streams malformed "
                 "(%zu weights, %zu indices)",
                 skin.boneWeights.size(), skin.boneIndices.size());
        return false;
    }

    boneCount_ = (int)bones;
    weights_ = skin.boneWeights;
    joints_.resize(skin.boneIndices.size());
    for (size_t i = 0; i < skin.boneIndices.size(); ++i) {
        uint32_t j = skin.boneIndices[i];
        joints_[i] = (uint16_t)(j < bones ? j : 0);
    }

    // Identity palette = bind pose, so the node renders sensibly before the
    // first setSkinningMatrices call.
    palette_.assign((size_t)boneCount_ * 16, 0.0f);
    for (int b = 0; b < boneCount_; ++b) {
        float* m = &palette_[(size_t)b * 16];
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    }
    return true;
}

bool SkinnedMeshNode::setSkinnedGeometry(std::shared_ptr<const SharedGeometry> geometry) {
    if (!geometry || !geometry->skinned()) return false;
    const int bones = geometry->skin.bones;
    setGeometry(std::move(geometry));
    weights_.clear();
    joints_.clear();
    boneCount_ = bones;
    everPosed_ = false;
    glideOver_ = 0.0f;
    skinGeneration_ = nextResourceGeneration();
    ++poseGeneration_;
    palette_.assign((size_t)boneCount_ * 16, 0.0f);
    for (int b = 0; b < boneCount_; ++b) {
        float* m = &palette_[(size_t)b * 16];
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    }
    return true;
}

bromath::AABB3 SkinnedMeshNode::posedLocalBounds() const {
    const bromath::AABB3& bind = localBounds();
    if (boneCount_ <= 0 || palette_.size() < (size_t)boneCount_ * 16)
        return bind;
    if (posedBoundsPose_ == poseGeneration_ && posedBoundsGeometry_ == geometryGeneration())
        return posedBounds_;
    bromath::AABB3 out = bromath::aempty3();
    for (int b = 0; b < boneCount_; ++b) {
        bromath::Mat4 m;
        std::memcpy(m.data, &palette_[(size_t)b * 16], sizeof(float) * 16);
        out = bromath::amerge(out, bromath::atransform(bind, m));
    }
    posedBounds_ = out;
    posedBoundsPose_ = poseGeneration_;
    posedBoundsGeometry_ = geometryGeneration();
    return out;
}

const SkinnedMeshNode::Posed* SkinnedMeshNode::posed() const {
    if (!skinReady() || palette_.size() < (size_t)boneCount_ * 16) return nullptr;
    const bromesh::MeshData& src = currentMesh();
    if (posed_ && posed_->source == &src && posed_->geometry == geometryGeneration() &&
        posed_->skin == skinGeneration_ && posed_->pose == poseGeneration_)
        return posed_.get();
    if (!posed_) posed_ = std::make_unique<Posed>();
    Posed& p = *posed_;
    p.source = &src;
    p.geometry = geometryGeneration();
    p.skin = skinGeneration_;
    p.pose = poseGeneration_;
    p.bvhMade = false;
    p.bounds = bromath::aempty3();
    p.mesh.uvs = src.uvs;
    p.mesh.indices = src.indices;

    const auto& weights = skinWeights();
    const auto& joints = skinJoints();
    const size_t count = src.vertexCount();
    const bool normals = src.hasNormals();
    p.mesh.positions.resize(count * 3);
    p.mesh.normals.resize(normals ? count * 3 : 0);
    for (size_t v = 0; v < count; ++v) {
        float m[12] = {};   // the four bones' matrices, weighted: three rows a column
        for (size_t k = v * 4; k < v * 4 + 4; ++k) {
            const float w = weights[k];
            if (w == 0.0f) continue;
            const float* b = &palette_[(size_t)joints[k] * 16];
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 3; ++r) m[c * 3 + r] += w * b[c * 4 + r];
        }
        const float* q = &src.positions[v * 3];
        bromath::Vec3 at{};
        at.x = m[0] * q[0] + m[3] * q[1] + m[6] * q[2] + m[9];
        at.y = m[1] * q[0] + m[4] * q[1] + m[7] * q[2] + m[10];
        at.z = m[2] * q[0] + m[5] * q[1] + m[8] * q[2] + m[11];
        p.mesh.positions[v * 3] = at.x;
        p.mesh.positions[v * 3 + 1] = at.y;
        p.mesh.positions[v * 3 + 2] = at.z;
        p.bounds = bromath::aexpand(p.bounds, at);
        if (!normals) continue;
        const float* n = &src.normals[v * 3];
        float t[3];
        for (int r = 0; r < 3; ++r) t[r] = m[r] * n[0] + m[3 + r] * n[1] + m[6 + r] * n[2];
        const float l = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        for (int r = 0; r < 3; ++r) p.mesh.normals[v * 3 + r] = l > 1e-12f ? t[r] / l : n[r];
    }
    return &p;
}

const bromesh::MeshData& SkinnedMeshNode::posedMesh() const {
    const Posed* p = posed();
    return p ? p->mesh : mesh();
}

bromath::AABB3 SkinnedMeshNode::posedBounds() const {
    const Posed* p = posed();
    return p ? p->bounds : localBounds();
}

const bromesh::MeshBVH& SkinnedMeshNode::posedBvh() const {
    if (!posed()) return bvh();
    if (!posed_->bvhMade) {
        posed_->bvh = bromesh::MeshBVH::build(posed_->mesh);
        posed_->bvhMade = true;
    }
    return posed_->bvh;
}

int SkinnedMeshNode::setSkinningMatrices(const float* mats, size_t count, float glideSec) {
    if (!mats || boneCount_ == 0) return 0;
    size_t n = count < (size_t)boneCount_ ? count : (size_t)boneCount_;
    if (n == 0) return 0;
    const size_t bytes = n * 16 * sizeof(float);
    if (glideSec > 0.0f && everPosed_) {
        if (std::memcmp(palette_.data(), mats, bytes) == 0) {
            glideOver_ = 0.0f;
            return (int)n;
        }
        glideFrom_ = palette_;
        glideTo_ = palette_;
        std::memcpy(glideTo_.data(), mats, bytes);
        glideAt_ = 0.0f;
        glideOver_ = glideSec;
        return (int)n;
    }
    glideOver_ = 0.0f;
    everPosed_ = true;
    if (std::memcmp(palette_.data(), mats, bytes) == 0) return (int)n;
    std::memcpy(palette_.data(), mats, bytes);
    ++poseGeneration_;
    return (int)n;
}

void SkinnedMeshNode::glide(float dtSec) {
    glideAt_ += dtSec;
    // (Within a hundredth of its end it is there: a frame's rounding must not
    // leave a last sliver of the way for the next one.)
    if (glideAt_ >= glideOver_ * 0.99f || glideTo_.size() != palette_.size()) {
        if (glideTo_.size() == palette_.size()) palette_.swap(glideTo_);
        glideOver_ = 0.0f;
    } else {
        const float k = glideAt_ / glideOver_;
        const float* a = glideFrom_.data();
        const float* b = glideTo_.data();
        float* p = palette_.data();
        for (size_t i = 0, n = palette_.size(); i < n; ++i) p[i] = a[i] + (b[i] - a[i]) * k;
    }
    ++poseGeneration_;
}

} // namespace bro::scene
