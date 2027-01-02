// Two-way GPU continuum coupling for bro::dynamics::World:
//   - writeColliders(): exports 64-byte (16 float) collider & velocity rows
//   - applyImpulsesBatch(): ingests 32-byte (8 float) linear/angular/point impulses
//   - updateHeightField(): mutates an existing Box3D heightfield body in place
#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;

std::size_t World::writeColliders(const std::uint32_t* bodies, std::size_t bodyCount,
                                  std::uint32_t layersMask, bool includeStatic,
                                  const ReferenceFrame* frame, const double* origin,
                                  float* outRows, std::size_t maxRows) const {
    if (!outRows || maxRows == 0) return 0;
    const double ox = origin ? origin[0] : 0.0;
    const double oy = origin ? origin[1] : 0.0;
    const double oz = origin ? origin[2] : 0.0;
    const ReferenceFrame* wf = impl_->frame.get();

    std::size_t written = 0;
    auto emit = [&](std::uint32_t slot) {
        if (written >= maxRows || !hasBody(slot)) return;
        const BodyRec& r = impl_->bodies[slot];
        if (!b3Body_IsValid(r.id)) return;
        if (!(r.layers & layersMask)) return;
        if (!includeStatic && r.fixed) return;

        const b3WorldTransform t = b3Body_GetTransform(r.id);
        PoseD pose;
        pose.p[0] = t.p.x; pose.p[1] = t.p.y; pose.p[2] = t.p.z;
        pose.q[0] = t.q.v.x; pose.q[1] = t.q.v.y; pose.q[2] = t.q.v.z; pose.q[3] = t.q.s;

        const b3Vec3 lv = r.fixed ? b3Vec3{0.0f, 0.0f, 0.0f} : b3Body_GetLinearVelocity(r.id);
        float vx = lv.x, vy = lv.y, vz = lv.z;

        if (wf != frame) {
            const b3Vec3 av = r.fixed ? b3Vec3{0.0f, 0.0f, 0.0f} : b3Body_GetAngularVelocity(r.id);
            const float inLin[3] = {lv.x, lv.y, lv.z};
            const float inAng[3] = {av.x, av.y, av.z};
            float outLin[3] = {0.0f, 0.0f, 0.0f};
            float outAng[3] = {0.0f, 0.0f, 0.0f};
            ReferenceFrame::transformVelocity(wf, frame, pose.p, inLin, inAng, outLin, outAng);
            vx = outLin[0];
            vy = outLin[1];
            vz = outLin[2];
            pose = ReferenceFrame::transformPose(wf, frame, pose);
        }

        float hx = 0.5f, hy = 0.5f, hz = 0.5f;
        if (r.snapGeom == 2) {
            hx = hy = hz = r.localRadius;
        } else if (r.snapGeom == 3) {
            hx = r.localRadius;
            hy = r.localHalfHeight;
            hz = r.localRadius;
        } else if (r.snapGeom == 1) {
            hx = r.localHalf[0];
            hy = r.localHalf[1];
            hz = r.localHalf[2];
        } else {
            const b3AABB& box = boundsOf(r);
            hx = std::max(1e-3f, 0.5f * (box.upperBound.x - box.lowerBound.x));
            hy = std::max(1e-3f, 0.5f * (box.upperBound.y - box.lowerBound.y));
            hz = std::max(1e-3f, 0.5f * (box.upperBound.z - box.lowerBound.z));
        }

        const float mass = r.fixed ? 0.0f : b3Body_GetMass(r.id);
        float* row = outRows + written * 16;
        row[0] = static_cast<float>(pose.p[0] - ox);
        row[1] = static_cast<float>(pose.p[1] - oy);
        row[2] = static_cast<float>(pose.p[2] - oz);
        row[3] = static_cast<float>(r.snapGeom);
        row[4] = static_cast<float>(pose.q[0]);
        row[5] = static_cast<float>(pose.q[1]);
        row[6] = static_cast<float>(pose.q[2]);
        row[7] = static_cast<float>(pose.q[3]);
        row[8] = hx;
        row[9] = hy;
        row[10] = hz;
        row[11] = mass;
        row[12] = vx;
        row[13] = vy;
        row[14] = vz;
        row[15] = static_cast<float>(slot);  // 0-based World body id (-1 = none)
        ++written;
    };

    if (bodies != nullptr) {
        for (std::size_t i = 0; i < bodyCount && written < maxRows; ++i) {
            emit(bodies[i]);
        }
    } else {
        for (std::uint32_t slot = 0; slot < impl_->bodies.size() && written < maxRows; ++slot) {
            emit(slot);
        }
    }
    return written;
}

std::size_t World::applyImpulsesBatch(const float* rows, std::size_t rowCount,
                                      const double* origin, float minImpulse) {
    if (!rows || rowCount == 0) return 0;
    const float minImp = std::max(0.0f, minImpulse);
    const float minImp2 = minImp * minImp;
    const double ox = origin ? origin[0] : 0.0;
    const double oy = origin ? origin[1] : 0.0;
    const double oz = origin ? origin[2] : 0.0;

    std::size_t applied = 0;
    for (std::size_t i = 0; i < rowCount; ++i) {
        const float* r = rows + i * 8;
        if (!std::isfinite(r[0]) || !std::isfinite(r[1]) || !std::isfinite(r[2]) || !std::isfinite(r[3]) ||
            !std::isfinite(r[4]) || !std::isfinite(r[5]) || !std::isfinite(r[6]) || !std::isfinite(r[7])) {
            continue;
        }
        if (r[0] < 0.0f || static_cast<double>(r[0]) >= static_cast<double>(impl_->bodies.size())) continue;
        const long long raw = std::llround(static_cast<double>(r[0]));
        if (raw < 0 || static_cast<std::uint64_t>(raw) >= impl_->bodies.size()) continue;
        const std::uint32_t slot = static_cast<std::uint32_t>(raw);
        if (!hasBody(slot)) continue;
        const BodyRec& rec = impl_->bodies[slot];
        if (rec.fixed || !b3Body_IsValid(rec.id)) continue;
        if (b3Body_GetType(rec.id) != b3_dynamicBody) continue;

        const float ix = r[1], iy = r[2], iz = r[3];
        const float ax = r[4], ay = r[5], az = r[6];
        const float mode = r[7];
        const float lin2 = ix * ix + iy * iy + iz * iz;
        const float aux2 = ax * ax + ay * ay + az * az;

        if (mode < 0.5f) {
            if (lin2 < minImp2 && aux2 < minImp2) continue;
            b3Body_SetAwake(rec.id, true);
            if (lin2 >= minImp2) {
                b3Body_ApplyLinearImpulseToCenter(rec.id, b3Vec3{ix, iy, iz}, true);
            }
            if (aux2 >= minImp2) {
                b3Body_ApplyAngularImpulse(rec.id, b3Vec3{ax, ay, az}, true);
            }
            ++applied;
        } else {
            if (lin2 < minImp2) continue;
            b3Body_SetAwake(rec.id, true);
            const b3Pos at{ox + static_cast<double>(ax), oy + static_cast<double>(ay), oz + static_cast<double>(az)};
            b3Body_ApplyLinearImpulse(rec.id, b3Vec3{ix, iy, iz}, at, true);
            ++applied;
        }
    }
    return applied;
}

bool World::updateHeightField(std::uint32_t body, const float* heights, int countX, int countZ,
                              const float scale[3], float minH, float maxH) {
    if (!impl_->hasValidBody(body) || !heights || countX < 2 || countZ < 2 || !finite3f(scale) ||
        !(scale[0] > 0.0f) || !(scale[1] > 0.0f) || !(scale[2] > 0.0f) ||
        !std::isfinite(minH) || !std::isfinite(maxH) || maxH < minH) {
        return false;
    }
    BodyRec& rec = impl_->bodies[body];
    if (!rec.heightField || !b3Body_IsValid(rec.id)) return false;

    const std::size_t n = static_cast<std::size_t>(countX) * static_cast<std::size_t>(countZ);
    std::vector<float> copy(heights, heights + n);
    for (float h : copy) {
        if (!std::isfinite(h)) return false;
    }
    b3HeightFieldDef hfd = {};
    hfd.heights = copy.data();
    hfd.materialIndices = nullptr;
    hfd.scale = v3(scale);
    hfd.countX = countX;
    hfd.countZ = countZ;
    hfd.globalMinimumHeight = minH;
    hfd.globalMaximumHeight = maxH;
    hfd.clockwiseWinding = false;
    b3HeightFieldData* newHf = b3CreateHeightField(&hfd);
    if (!newHf) return false;

    // Preserve existing shape filter and surface material properties.
    b3ShapeDef sd = b3DefaultShapeDef();
    sd.density = 0.0f;
    sd.baseMaterial.friction = 0.6f;
    sd.baseMaterial.restitution = 0.0f;
    sd.enableContactEvents = false;
    sd.enableHitEvents = false;
    sd.filter.categoryBits = rec.layers;
    sd.filter.maskBits = ~0u;

    const int oldShapeCount = b3Body_GetShapeCount(rec.id);
    std::vector<b3ShapeId> oldShapes(static_cast<std::size_t>(std::max(0, oldShapeCount)));
    if (oldShapeCount > 0) {
        b3Body_GetShapes(rec.id, oldShapes.data(), oldShapeCount);
        sd.baseMaterial.friction = b3Shape_GetFriction(oldShapes[0]);
        sd.baseMaterial.restitution = b3Shape_GetRestitution(oldShapes[0]);
        sd.filter = b3Shape_GetFilter(oldShapes[0]);
    }
    for (b3ShapeId s : oldShapes) {
        b3DestroyShape(s, false);
    }
    b3DestroyHeightField(rec.heightField);
    rec.heightField = newHf;
    b3CreateHeightFieldShape(rec.id, &sd, newHf);
    rec.aabbShapes = -1;
    rec.extentSize = std::max(4.0f, std::sqrt(static_cast<float>(countX) * scale[0] *
                                              static_cast<float>(countZ) * scale[2]));

    // Wake dynamic bodies overlapping the updated heightfield bounds.
    const b3AABB& hfBox = boundsOf(rec);
    for (std::uint32_t s = 0; s < impl_->bodies.size(); ++s) {
        if (s == body || !hasBody(s)) continue;
        const BodyRec& other = impl_->bodies[s];
        if (other.fixed || !b3Body_IsValid(other.id)) continue;
        const b3AABB& ob = boundsOf(other);
        if (ob.lowerBound.x <= hfBox.upperBound.x && ob.upperBound.x >= hfBox.lowerBound.x &&
            ob.lowerBound.y <= hfBox.upperBound.y + 1.0f && ob.upperBound.y >= hfBox.lowerBound.y - 1.0f &&
            ob.lowerBound.z <= hfBox.upperBound.z && ob.upperBound.z >= hfBox.lowerBound.z) {
            b3Body_SetAwake(other.id, true);
        }
    }

    impl_->staticSnapDirty = true;
    impl_->snapshotDirty = true;
    return true;
}

}  // namespace bro::dynamics
