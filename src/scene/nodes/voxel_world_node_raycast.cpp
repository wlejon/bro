// Exact hierarchical CPU SVDAG + 4x4x4 brick raycast for VoxelWorldNode.
// Handles rays originating inside carved rooms/caves/doorways cleanly.
#include "scene/nodes/voxel_world_node.h"

#include <bromath/vec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::scene {

namespace {

bool clipRayBox(const float o[3], const float d[3], const float mn[3], const float mx[3],
                float maxT, float& outT0, float& outT1, int& outEnterAxis, float& outEnterSign) {
    float t0 = 0.0f;
    float t1 = maxT;
    int enterAxis = -1;
    float enterSign = 1.0f;
    for (int a = 0; a < 3; ++a) {
        if (std::fabs(d[a]) < 1e-8f) {
            if (o[a] < mn[a] || o[a] > mx[a]) return false;
        } else {
            const float inv = 1.0f / d[a];
            float ta = (mn[a] - o[a]) * inv;
            float tb = (mx[a] - o[a]) * inv;
            float s = -1.0f;
            if (ta > tb) {
                std::swap(ta, tb);
                s = 1.0f;
            }
            if (ta > t0) {
                t0 = ta;
                enterAxis = a;
                enterSign = s;
            }
            t1 = std::min(t1, tb);
            if (t0 > t1) return false;
        }
    }
    outT0 = t0;
    outT1 = t1;
    outEnterAxis = enterAxis;
    outEnterSign = enterSign;
    return t1 > 0.0f;
}

// Compute the exit ray parameter `t` from axis-aligned cell [cmin, cmax] in [0,1]^3.
float cellExitT(const float uo[3], const float ud[3], const float cmin[3], const float cmax[3],
                int& outAxis, float& outSign) {
    float bestT = 1e30f;
    outAxis = 1;
    outSign = 1.0f;
    for (int a = 0; a < 3; ++a) {
        if (ud[a] > 1e-8f) {
            const float t = (cmax[a] - uo[a]) / ud[a];
            if (t < bestT) {
                bestT = t;
                outAxis = a;
                outSign = -1.0f;  // entering next cell from its -a face
            }
        } else if (ud[a] < -1e-8f) {
            const float t = (cmin[a] - uo[a]) / ud[a];
            if (t < bestT) {
                bestT = t;
                outAxis = a;
                outSign = 1.0f;   // entering next cell from its +a face
            }
        }
    }
    return bestT;
}

// Descend from `rootNode` at normalized point `u` in [0,1)^3; reports whether solid
// (and not carved) AND returns the axis-aligned cell [cmin, cmax] that can be skipped
// in one step when empty or uniform-carve.
bool probeDagCell(const bromesh::VoxelDagPool& pool, uint32_t rootNode, uint32_t maxDepth,
                  uint32_t animTick, const float u[3], float cmin[3], float cmax[3]) {
    uint32_t cur = pool.resolveChildRef(rootNode, animTick);
    const auto& nodes = pool.nodes();
    const auto& children = pool.children();
    const auto& bricks = pool.bricks();
    if (cur == bromesh::kDagNullNode || cur >= nodes.size()) {
        cmin[0] = cmin[1] = cmin[2] = 0.0f;
        cmax[0] = cmax[1] = cmax[2] = 1.0f;
        return false;
    }

    float bmin[3] = {0.0f, 0.0f, 0.0f};
    float size = 1.0f;
    for (uint32_t depth = 0; depth < maxDepth; ++depth) {
        if (cur >= nodes.size()) break;
        const bromesh::DagNode& n = nodes[cur];
        const uint32_t flags = bromesh::dag_pack::flagsOf(n);
        if ((flags & bromesh::kDagFlagUniformCarve) != 0u) {
            for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
            return false;
        }
        const float half = size * 0.5f;
        const int ox = (u[0] >= bmin[0] + half) ? 1 : 0;
        const int oy = (u[1] >= bmin[1] + half) ? 1 : 0;
        const int oz = (u[2] >= bmin[2] + half) ? 1 : 0;
        const uint32_t oct = static_cast<uint32_t>(ox | (oy << 1) | (oz << 2));
        bmin[0] += ox ? half : 0.0f;
        bmin[1] += oy ? half : 0.0f;
        bmin[2] += oz ? half : 0.0f;
        size = half;

        const uint32_t solidMask = bromesh::dag_pack::solidMaskOf(n);
        const uint32_t validMask = bromesh::dag_pack::validMaskOf(n);
        const uint32_t bit = 1u << oct;
        if ((solidMask & bit) == 0u) {
            for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
            return false;
        }
        const uint32_t below = validMask & (bit - 1u);
        const uint32_t childIdx = n.childBase + bromesh::dag_pack::popcount8(below);
        if (childIdx >= children.size()) {
            for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
            return false;
        }
        const bool isLeaf = (bromesh::dag_pack::leafMaskOf(n) & bit) != 0u;
        const uint32_t ref = pool.resolveChildRef(children[childIdx], animTick);
        if (ref == bromesh::kDagNullNode) {
            for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
            return false;
        }
        if (isLeaf) {
            if (ref >= bricks.size()) {
                for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
                return false;
            }
            const bromesh::DagBrick& br = bricks[ref];
            if ((br.flags & bromesh::kBrickFlagUniformCarve) != 0u) {
                for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
                return false;
            }
            const float vox = size * 0.25f;
            const int lx = std::clamp(static_cast<int>(std::floor((u[0] - bmin[0]) / vox)), 0, 3);
            const int ly = std::clamp(static_cast<int>(std::floor((u[1] - bmin[1]) / vox)), 0, 3);
            const int lz = std::clamp(static_cast<int>(std::floor((u[2] - bmin[2]) / vox)), 0, 3);
            cmin[0] = bmin[0] + lx * vox; cmax[0] = cmin[0] + vox;
            cmin[1] = bmin[1] + ly * vox; cmax[1] = cmin[1] + vox;
            cmin[2] = bmin[2] + lz * vox; cmax[2] = cmin[2] + vox;
            const int bIdx = lx + (ly << 2) + (lz << 4);
            const uint32_t mask = 1u << static_cast<uint32_t>(bIdx & 31);
            const bool solid = ((bIdx < 32 ? br.solidLo : br.solidHi) & mask) != 0u;
            const bool carve = ((bIdx < 32 ? br.carveLo : br.carveHi) & mask) != 0u;
            return solid && !carve;
        }
        cur = ref;
    }
    for (int a = 0; a < 3; ++a) { cmin[a] = bmin[a]; cmax[a] = bmin[a] + size; }
    return false;
}

}  // namespace

bool VoxelWorldNode::raycast(const bromath::Vec3& origin, const bromath::Vec3& unitDir,
                             float maxDist, VoxelRayHit& outHit) const {
    outHit = VoxelRayHit{};
    if (!(maxDist > 1e-3f) || regions_.empty()) return false;

    float bestDist = maxDist;
    bool anyHit = false;

    for (const VoxelRegion& reg : regions_) {
        if ((reg.flags & kVoxelRegionEnabled) == 0u) continue;
        if (reg.rootNode == bromesh::kDagNullNode) continue;
        const float ext = reg.extent();
        if (!(ext > 1e-4f)) continue;

        double orgW[3];
        reg.originWorld(orgW);
        const bromath::Vec3 relO{
            static_cast<float>(origin.x - orgW[0]),
            static_cast<float>(origin.y - orgW[1]),
            static_cast<float>(origin.z - orgW[2]),
        };
        const bromath::Vec3 rAxis{reg.right[0], reg.right[1], reg.right[2]};
        const bromath::Vec3 uAxis{reg.up[0], reg.up[1], reg.up[2]};
        const bromath::Vec3 fAxis{reg.forward[0], reg.forward[1], reg.forward[2]};

        const float invExt = 1.0f / ext;
        const float uo[3] = {
            bromath::vdot(relO, rAxis) * invExt,
            bromath::vdot(relO, uAxis) * invExt,
            bromath::vdot(relO, fAxis) * invExt,
        };
        const float ud[3] = {
            bromath::vdot(unitDir, rAxis) * invExt,
            bromath::vdot(unitDir, uAxis) * invExt,
            bromath::vdot(unitDir, fAxis) * invExt,
        };

        const bool hasContent = reg.contentMin[0] <= reg.contentMax[0] &&
                                reg.contentMin[1] <= reg.contentMax[1] &&
                                reg.contentMin[2] <= reg.contentMax[2];
        const float mn[3] = {
            hasContent ? std::clamp(reg.contentMin[0], 0.0f, 1.0f) : 0.0f,
            hasContent ? std::clamp(reg.contentMin[1], 0.0f, 1.0f) : 0.0f,
            hasContent ? std::clamp(reg.contentMin[2], 0.0f, 1.0f) : 0.0f,
        };
        const float mx[3] = {
            hasContent ? std::clamp(reg.contentMax[0], 0.0f, 1.0f) : 1.0f,
            hasContent ? std::clamp(reg.contentMax[1], 0.0f, 1.0f) : 1.0f,
            hasContent ? std::clamp(reg.contentMax[2], 0.0f, 1.0f) : 1.0f,
        };

        float t0 = 0.0f, t1 = 0.0f;
        int lastAxis = -1;
        float lastSign = 1.0f;
        if (!clipRayBox(uo, ud, mn, mx, bestDist, t0, t1, lastAxis, lastSign)) continue;

        const float minStep = std::max(1e-4f, reg.voxelSize * 0.02f);
        float t = std::max(t0, 1e-3f);
        const uint32_t tick = animTick_ + reg.animTickOffset;
        const uint32_t maxSteps = std::max<uint32_t>(256u, (4u << reg.maxDepth) * 4u);

        for (uint32_t step = 0; step < maxSteps && t < t1 && t < bestDist; ++step) {
            const float sampleT = std::min(t + minStep * 0.25f, t1);
            const float u[3] = {
                uo[0] + ud[0] * sampleT,
                uo[1] + ud[1] * sampleT,
                uo[2] + ud[2] * sampleT,
            };
            if (u[0] < 0.0f || u[0] >= 1.0f || u[1] < 0.0f || u[1] >= 1.0f || u[2] < 0.0f || u[2] >= 1.0f) {
                break;
            }

            float cmin[3], cmax[3];
            if (probeDagCell(pool_, reg.rootNode, reg.maxDepth, tick, u, cmin, cmax)) {
                bestDist = t;
                anyHit = true;
                outHit.hit = true;
                outHit.distance = t;
                outHit.point[0] = origin.x + unitDir.x * t;
                outHit.point[1] = origin.y + unitDir.y * t;
                outHit.point[2] = origin.z + unitDir.z * t;
                float ln[3] = {0.0f, 0.0f, 0.0f};
                if (lastAxis >= 0 && lastAxis < 3) {
                    ln[lastAxis] = lastSign;
                } else {
                    ln[1] = 1.0f;
                }
                bromath::Vec3 wn = rAxis * ln[0] + uAxis * ln[1] + fAxis * ln[2];
                const float nlen = bromath::vlen(wn);
                if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                outHit.normal[0] = wn.x;
                outHit.normal[1] = wn.y;
                outHit.normal[2] = wn.z;
                outHit.transmission = (reg.flags & kVoxelRegionFoliage) ? 0.65f : 0.0f;
                outHit.regionId = reg.id;
                break;
            }

            int nextAxis = 1;
            float nextSign = 1.0f;
            const float exitT = cellExitT(uo, ud, cmin, cmax, nextAxis, nextSign);
            t = std::max(t + minStep, exitT + minStep * 0.25f);
            lastAxis = nextAxis;
            lastSign = nextSign;
        }
    }

    return anyHit;
}

}  // namespace bro::scene
