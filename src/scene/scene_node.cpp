#include "scene/scene_node.h"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace bro::scene {

using bromath::Vec3;
using bromath::Quat;
using bromath::Mat4;

std::atomic<uint32_t> SceneNode::s_nextId{1};

SceneNode::SceneNode(const std::string& name)
    : id_(s_nextId.fetch_add(1, std::memory_order_relaxed)), name_(name) {}

SceneNode::~SceneNode() {
    // Detach from parent
    if (parent_) {
        auto& siblings = parent_->children_;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
    }
    // Orphan children
    for (auto* child : children_) {
        child->parent_ = nullptr;
    }
}

// A node put where it already is, as an app that writes every node's place each
// frame does, has not moved: marked dirty it would be a caster that moves each
// frame, out of the shadow cache, and all that hangs on its matrix worked out
// anew.
void SceneNode::setPosition(float x, float y, float z) { setPosition(Vec3{x, y, z}); }

void SceneNode::setPosition(const Vec3& pos) {
    if (pos.x == position_.x && pos.y == position_.y && pos.z == position_.z) return;
    position_ = pos;
    localDirty_ = true;
    markDirty();
}

namespace {
std::atomic<uint64_t> g_originEdits{0};
}

uint64_t SceneNode::originEdits() { return g_originEdits.load(std::memory_order_relaxed); }

void SceneNode::setOrigin(double x, double y, double z) {
    if (hasOrigin_ && origin_[0] == x && origin_[1] == y && origin_[2] == z) return;
    g_originEdits.fetch_add(1, std::memory_order_relaxed);
    const std::array<double, 3> prev = origin_;
    const bool had = hasOrigin_;
    hasOrigin_ = true;
    origin_ = {x, y, z};
    if (had) {
        // Preserve the existing sceneOrigin delta until rebaseOrigin() is called.
        const double sceneOx = prev[0] - static_cast<double>(originOffset_.x);
        const double sceneOy = prev[1] - static_cast<double>(originOffset_.y);
        const double sceneOz = prev[2] - static_cast<double>(originOffset_.z);
        originOffset_ = {
            static_cast<float>(x - sceneOx),
            static_cast<float>(y - sceneOy),
            static_cast<float>(z - sceneOz),
        };
    } else {
        originOffset_ = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    }
    localDirty_ = true;
    markDirty();
}

void SceneNode::clearOrigin() {
    if (!hasOrigin_) return;
    g_originEdits.fetch_add(1, std::memory_order_relaxed);
    hasOrigin_ = false;
    origin_ = {0.0, 0.0, 0.0};
    originOffset_ = {0.0f, 0.0f, 0.0f};
    localDirty_ = true;
    markDirty();
}

void SceneNode::rebaseOrigin(const std::array<double, 3>& sceneOrigin) const {
    if (!hasOrigin_) return;
    const Vec3 next{
        static_cast<float>(origin_[0] - sceneOrigin[0]),
        static_cast<float>(origin_[1] - sceneOrigin[1]),
        static_cast<float>(origin_[2] - sceneOrigin[2]),
    };
    if (next.x == originOffset_.x && next.y == originOffset_.y && next.z == originOffset_.z) return;
    originOffset_ = next;
    localDirty_ = true;
    markMatrixDirtyOnly();
}

void SceneNode::markMatrixDirtyOnly() const {
    if (dirty_) return;
    dirty_ = true;
    for (auto* child : children_) {
        child->markMatrixDirtyOnly();
    }
}

void SceneNode::worldTransformD(const std::array<double, 3>& sceneOrigin,
                                double outPos[3], float outBasis[3][3]) const {
    if (!parent_) {
        const Mat4& L = localMatrix();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) outBasis[r][c] = L.at(r, c);
        if (hasOrigin_) {
            outPos[0] = origin_[0] + static_cast<double>(position_.x);
            outPos[1] = origin_[1] + static_cast<double>(position_.y);
            outPos[2] = origin_[2] + static_cast<double>(position_.z);
        } else {
            outPos[0] = sceneOrigin[0] + static_cast<double>(position_.x);
            outPos[1] = sceneOrigin[1] + static_cast<double>(position_.y);
            outPos[2] = sceneOrigin[2] + static_cast<double>(position_.z);
        }
        return;
    }
    double pPos[3];
    float pBasis[3][3];
    parent_->worldTransformD(sceneOrigin, pPos, pBasis);
    const Mat4& L = localMatrix();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            outBasis[r][c] = pBasis[r][0] * L.at(0, c) + pBasis[r][1] * L.at(1, c) + pBasis[r][2] * L.at(2, c);
        }
    }
    if (hasOrigin_) {
        const double lx = origin_[0] - sceneOrigin[0] + static_cast<double>(position_.x);
        const double ly = origin_[1] - sceneOrigin[1] + static_cast<double>(position_.y);
        const double lz = origin_[2] - sceneOrigin[2] + static_cast<double>(position_.z);
        // Anchored child of an unrotated/identity root preserves exact f64 world coordinates.
        const bool parentIsIdentityOrigin =
            !parent_->parent_ && !parent_->hasOrigin_ &&
            parent_->position_.x == 0.0f && parent_->position_.y == 0.0f && parent_->position_.z == 0.0f &&
            pBasis[0][0] == 1.0f && pBasis[1][1] == 1.0f && pBasis[2][2] == 1.0f &&
            pBasis[0][1] == 0.0f && pBasis[0][2] == 0.0f && pBasis[1][0] == 0.0f &&
            pBasis[1][2] == 0.0f && pBasis[2][0] == 0.0f && pBasis[2][1] == 0.0f;
        if (parentIsIdentityOrigin) {
            outPos[0] = origin_[0] + static_cast<double>(position_.x);
            outPos[1] = origin_[1] + static_cast<double>(position_.y);
            outPos[2] = origin_[2] + static_cast<double>(position_.z);
            return;
        }
        for (int r = 0; r < 3; ++r) {
            outPos[r] = pPos[r] + pBasis[r][0] * lx + pBasis[r][1] * ly + pBasis[r][2] * lz;
        }
        return;
    }
    const double lx = static_cast<double>(position_.x);
    const double ly = static_cast<double>(position_.y);
    const double lz = static_cast<double>(position_.z);
    for (int r = 0; r < 3; ++r) {
        outPos[r] = pPos[r] + pBasis[r][0] * lx + pBasis[r][1] * ly + pBasis[r][2] * lz;
    }
}

void SceneNode::setRotation(const Quat& q) {
    eulerValid_ = false;
    if (q.x == rotation_.x && q.y == rotation_.y && q.z == rotation_.z && q.w == rotation_.w) return;
    rotation_ = q;
    localDirty_ = true;
    markDirty();
}

void SceneNode::setRotationEuler(float rx, float ry, float rz) {
    const Quat q = bromath::qfromEuler(rx, ry, rz);
    euler_ = {rx, ry, rz};
    eulerValid_ = true;
    // (Turned to where it is already, it has not moved: its shadow stands.)
    if (q.x == rotation_.x && q.y == rotation_.y && q.z == rotation_.z && q.w == rotation_.w) return;
    rotation_ = q;
    localDirty_ = true;
    markDirty();
}

void SceneNode::setRotationZ(float radians) {
    const Quat q = bromath::qaxisAngle({0, 0, 1}, radians);
    euler_ = {0, 0, radians};
    eulerValid_ = true;
    if (q.x == rotation_.x && q.y == rotation_.y && q.z == rotation_.z && q.w == rotation_.w) return;
    rotation_ = q;
    localDirty_ = true;
    markDirty();
}

const Vec3& SceneNode::rotationEuler() const {
    if (!eulerValid_) {
        euler_ = bromath::qtoEuler(rotation_);
        eulerValid_ = true;
    }
    return euler_;
}

void SceneNode::setScale(float sx, float sy, float sz) { setScale(Vec3{sx, sy, sz}); }

void SceneNode::setScale(const Vec3& s) {
    if (s.x == scale_.x && s.y == scale_.y && s.z == scale_.z) return;
    scale_ = s;
    localDirty_ = true;
    markDirty();
}

void SceneNode::setScale2D(float sx, float sy) {
    if (sx == scale_.x && sy == scale_.y) return;
    scale_.x = sx;
    scale_.y = sy;
    localDirty_ = true;
    markDirty();
}

void SceneNode::setScalePartial(const float* values, size_t count) {
    if (count == 0 || !values) return;
    if (count == 1) {
        scale_ = {values[0], values[0], values[0]};
    } else if (count == 2) {
        scale_.x = values[0];
        scale_.y = values[1];
    } else {
        scale_ = {values[0], values[1], values[2]};
    }
    localDirty_ = true;
    markDirty();
}

void SceneNode::addChild(SceneNode* child) {
    if (!child || child == this) return;
    if (child->parent_) child->removeFromParent();
    child->parent_ = this;
    children_.push_back(child);
    child->markDirty();
}

void SceneNode::removeChild(SceneNode* child) {
    if (!child) return;
    auto it = std::find(children_.begin(), children_.end(), child);
    if (it != children_.end()) {
        (*it)->parent_ = nullptr;
        children_.erase(it);
    }
}

void SceneNode::removeFromParent() {
    if (parent_) parent_->removeChild(this);
}

const Mat4& SceneNode::localMatrix() const {
    if (localDirty_) updateLocalMatrix();
    return localMatrix_;
}

const Mat4& SceneNode::worldMatrix() const {
    if (dirty_) updateWorldMatrix();
    return worldMatrix_;
}

Vec3 SceneNode::localToWorld(const Vec3& local) const {
    return bromath::mtransformPoint(worldMatrix(), local);
}

// Build a quaternion from an orthonormal world basis (columns = images of
// local +X/+Y/+Z). Standard matrix->quat conversion (Shepperd's branching).
static Quat quatFromBasis(const Vec3& x, const Vec3& y, const Vec3& z) {
    const float m00 = x.x, m01 = y.x, m02 = z.x;
    const float m10 = x.y, m11 = y.y, m12 = z.y;
    const float m20 = x.z, m21 = y.z, m22 = z.z;
    const float tr = m00 + m11 + m22;
    Quat q;
    if (tr > 0.0f) {
        float s = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    } else {
        float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return bromath::qnorm(q);
}

void SceneNode::lookAt(const Vec3& worldTarget, const Vec3& up) {
    const Mat4& M = worldMatrix();
    const Vec3 pos{M.at(0, 3), M.at(1, 3), M.at(2, 3)};
    Vec3 fwd = worldTarget - pos;
    if (bromath::vlen2(fwd) < 1e-12f) return;
    fwd = bromath::vnorm(fwd);
    Vec3 right = bromath::vcross(fwd, up);
    if (bromath::vlen2(right) < 1e-12f) {
        // Target along the up axis — pick any perpendicular fallback.
        right = bromath::vcross(fwd, Vec3{1, 0, 0});
        if (bromath::vlen2(right) < 1e-12f) right = bromath::vcross(fwd, Vec3{0, 0, 1});
    }
    right = bromath::vnorm(right);
    const Vec3 upOrtho = bromath::vcross(right, fwd);
    // Camera convention: local -Z looks at the target, so +Z maps to -fwd.
    const Quat qWorld = quatFromBasis(right, upOrtho,
                                      {-fwd.x, -fwd.y, -fwd.z});
    // World -> local: strip the ancestor rotation chain (exact for pure TRS;
    // ancestor non-uniform scale is deliberately ignored — see header).
    Quat qParent{0, 0, 0, 1};
    for (SceneNode* p = parent_; p; p = p->parent_) {
        qParent = bromath::qmul(p->rotation_, qParent);
    }
    setRotation(bromath::qnorm(
        bromath::qmul(bromath::qconjugate(qParent), qWorld)));
}

void SceneNode::traverse(const std::function<void(SceneNode*)>& fn) {
    fn(this);
    for (auto* child : children_) {
        child->traverse(fn);
    }
}

void SceneNode::markDirty() {
    // Always bump the mutation counter, even when already dirty: consumers
    // (shadow-tile cache) compare generations captured at render time, and
    // rendering computes worldMatrix() which clears dirty_ — so the first
    // post-render mutation always lands a bump. Only stop propagating down
    // when this subtree was already marked by markDirty() (not merely by
    // rebaseOrigin()'s markMatrixDirtyOnly()).
    ++changeGeneration_;
    ++moveGeneration_;
    if (dirty_ && movedThisDirty_) return;
    dirty_ = true;
    movedThisDirty_ = true;
    for (auto* child : children_) {
        child->markDirty();
    }
}

void SceneNode::updateLocalMatrix() const {
    const Vec3 pos = hasOrigin_ ? (position_ + originOffset_) : position_;
    localMatrix_ = bromath::mfromTRS(pos, rotation_, scale_);
    localDirty_ = false;
}

void SceneNode::updateWorldMatrix() const {
    if (localDirty_) updateLocalMatrix();
    if (parent_) {
        worldMatrix_ = bromath::mmul(parent_->worldMatrix(), localMatrix_);
    } else {
        worldMatrix_ = localMatrix_;
    }
    dirty_ = false;
    movedThisDirty_ = false;
}

} // namespace bro::scene
