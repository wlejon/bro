// Greedy-merged world-space boundary mesh extractor for VoxelWorldNode SVDAG regions.
// Used by bro.eye.structure and bro.ai.game.bakeNavMesh so carved voxel rooms, caves,
// and doorways participate identically to triangle meshes.
#include "scene/nodes/voxel_world_node.h"

#include <bromath/vec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::scene {
namespace {

bool isPointSolid(const bromesh::VoxelDagPool& pool, uint32_t rootNode, uint32_t maxDepth,
                  uint32_t animTick, const float u[3]) {
    if (u[0] < 0.0f || u[0] >= 1.0f || u[1] < 0.0f || u[1] >= 1.0f || u[2] < 0.0f || u[2] >= 1.0f) {
        return false;
    }
    uint32_t cur = pool.resolveChildRef(rootNode, animTick);
    const auto& nodes = pool.nodes();
    const auto& children = pool.children();
    const auto& bricks = pool.bricks();
    if (cur == bromesh::kDagNullNode || cur >= nodes.size()) return false;

    float bmin[3] = {0.0f, 0.0f, 0.0f};
    float size = 1.0f;
    for (uint32_t depth = 0; depth < maxDepth; ++depth) {
        if (cur >= nodes.size()) return false;
        const bromesh::DagNode& n = nodes[cur];
        if ((bromesh::dag_pack::flagsOf(n) & bromesh::kDagFlagUniformCarve) != 0u) return false;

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
        if ((solidMask & bit) == 0u) return false;

        const uint32_t below = validMask & (bit - 1u);
        const uint32_t childIdx = n.childBase + bromesh::dag_pack::popcount8(below);
        if (childIdx >= children.size()) return false;

        const bool isLeaf = (bromesh::dag_pack::leafMaskOf(n) & bit) != 0u;
        const uint32_t ref = pool.resolveChildRef(children[childIdx], animTick);
        if (ref == bromesh::kDagNullNode) return false;

        if (isLeaf) {
            if (ref >= bricks.size()) return false;
            const bromesh::DagBrick& br = bricks[ref];
            if ((br.flags & bromesh::kBrickFlagUniformCarve) != 0u) return false;
            const float vox = size * 0.25f;
            const int lx = std::clamp(static_cast<int>(std::floor((u[0] - bmin[0]) / vox)), 0, 3);
            const int ly = std::clamp(static_cast<int>(std::floor((u[1] - bmin[1]) / vox)), 0, 3);
            const int lz = std::clamp(static_cast<int>(std::floor((u[2] - bmin[2]) / vox)), 0, 3);
            const int bIdx = lx + (ly << 2) + (lz << 4);
            const uint32_t mask = 1u << static_cast<uint32_t>(bIdx & 31);
            const bool solid = ((bIdx < 32 ? br.solidLo : br.solidHi) & mask) != 0u;
            const bool carve = ((bIdx < 32 ? br.carveLo : br.carveHi) & mask) != 0u;
            return solid && !carve;
        }
        cur = ref;
    }
    return false;
}

struct RegionExtractCtx {
    const bromesh::VoxelDagPool& pool;
    const VoxelRegion& reg;
    const bromath::AABB3* worldFilter = nullptr;
    size_t maxTriangles = 0;
    uint32_t tick = 0;
    double orgW[3] = {0.0, 0.0, 0.0};
    bromath::Vec3 rAxis{1.0f, 0.0f, 0.0f};
    bromath::Vec3 uAxis{0.0f, 1.0f, 0.0f};
    bromath::Vec3 fAxis{0.0f, 0.0f, 1.0f};
    float extent = 1.0f;
    bool flipWinding = false;
    bromesh::MeshData& out;

    bromath::Vec3 toWorld(float ux, float uy, float uz) const noexcept {
        const float sx = ux * extent;
        const float sy = uy * extent;
        const float sz = uz * extent;
        return {
            static_cast<float>(orgW[0]) + rAxis.x * sx + uAxis.x * sy + fAxis.x * sz,
            static_cast<float>(orgW[1]) + rAxis.y * sx + uAxis.y * sy + fAxis.y * sz,
            static_cast<float>(orgW[2]) + rAxis.z * sx + uAxis.z * sy + fAxis.z * sz,
        };
    }

    bromath::AABB3 cellWorldBox(const float bmin[3], float size) const noexcept {
        bromath::AABB3 box = bromath::aempty3();
        for (int i = 0; i < 8; ++i) {
            box = bromath::aexpand(box, toWorld(
                bmin[0] + ((i & 1) ? size : 0.0f),
                bmin[1] + ((i & 2) ? size : 0.0f),
                bmin[2] + ((i & 4) ? size : 0.0f)));
        }
        return box;
    }

    bool triBudgetFull() const noexcept {
        return maxTriangles > 0 && (out.indices.size() / 3) >= maxTriangles;
    }

    void emitQuad(const bromath::Vec3& p0, const bromath::Vec3& p1,
                  const bromath::Vec3& p2, const bromath::Vec3& p3,
                  const bromath::Vec3& n) {
        if (maxTriangles > 0 && (out.indices.size() / 3) + 2 > maxTriangles) return;
        const uint32_t base = static_cast<uint32_t>(out.positions.size() / 3);
        const bromath::Vec3 pts[4] = {p0, p1, p2, p3};
        for (const auto& p : pts) {
            out.positions.push_back(p.x);
            out.positions.push_back(p.y);
            out.positions.push_back(p.z);
            out.normals.push_back(n.x);
            out.normals.push_back(n.y);
            out.normals.push_back(n.z);
        }
        if (!flipWinding) {
            out.indices.push_back(base + 0);
            out.indices.push_back(base + 1);
            out.indices.push_back(base + 2);
            out.indices.push_back(base + 0);
            out.indices.push_back(base + 2);
            out.indices.push_back(base + 3);
        } else {
            out.indices.push_back(base + 0);
            out.indices.push_back(base + 2);
            out.indices.push_back(base + 1);
            out.indices.push_back(base + 0);
            out.indices.push_back(base + 3);
            out.indices.push_back(base + 2);
        }
    }

    void emitBrick(const bromesh::DagBrick& br, const float bmin[3], float size) {
        if (triBudgetFull()) return;
        if ((br.flags & bromesh::kBrickFlagUniformCarve) != 0u) return;

        const uint64_t solid64 = static_cast<uint64_t>(br.solidLo) | (static_cast<uint64_t>(br.solidHi) << 32u);
        const uint64_t carve64 = static_cast<uint64_t>(br.carveLo) | (static_cast<uint64_t>(br.carveHi) << 32u);
        const uint64_t occ = solid64 & ~carve64;
        if (occ == 0ull) return;

        const float vox = size * 0.25f;

        auto brickOcc = [&](int x, int y, int z) -> bool {
            if (x >= 0 && x < 4 && y >= 0 && y < 4 && z >= 0 && z < 4) {
                const int bit = x + (y << 2) + (z << 4);
                return ((occ >> static_cast<uint32_t>(bit)) & 1ull) != 0ull;
            }
            const float u[3] = {
                bmin[0] + (static_cast<float>(x) + 0.5f) * vox,
                bmin[1] + (static_cast<float>(y) + 0.5f) * vox,
                bmin[2] + (static_cast<float>(z) + 0.5f) * vox,
            };
            return isPointSolid(pool, reg.rootNode, reg.maxDepth, tick, u);
        };

        // 6 faces: 0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z
        // Each face has normalAxis, normalSign, uAxis, vAxis such that uAxis x vAxis = normalSign * normalAxis.
        struct FaceSpec {
            int nAxis;
            int nSign;
            int uAxis;
            int vAxis;
        };
        static constexpr FaceSpec kFaces[6] = {
            {0, +1, 1, 2}, // +X: Y x Z = +X
            {0, -1, 2, 1}, // -X: Z x Y = -X
            {1, +1, 2, 0}, // +Y: Z x X = +Y
            {1, -1, 0, 2}, // -Y: X x Z = -Y
            {2, +1, 0, 1}, // +Z: X x Y = +Z
            {2, -1, 1, 0}, // -Z: Y x X = -Z
        };

        const bromath::Vec3 axes[3] = {rAxis, uAxis, fAxis};

        for (int f = 0; f < 6 && !triBudgetFull(); ++f) {
            const FaceSpec& fs = kFaces[f];
            bromath::Vec3 wn = axes[fs.nAxis] * static_cast<float>(fs.nSign);
            const float nlen = bromath::vlen(wn);
            if (nlen > 1e-6f) wn = wn * (1.0f / nlen);
            if (flipWinding) wn = wn * -1.0f;

            for (int slice = 0; slice < 4 && !triBudgetFull(); ++slice) {
                uint8_t mask[4][4]{};
                bool any = false;
                for (int v = 0; v < 4; ++v) {
                    for (int u = 0; u < 4; ++u) {
                        int c[3];
                        c[fs.nAxis] = slice;
                        c[fs.uAxis] = u;
                        c[fs.vAxis] = v;
                        const int bit = c[0] + (c[1] << 2) + (c[2] << 4);
                        if (((occ >> static_cast<uint32_t>(bit)) & 1ull) == 0ull) continue;
                        int nc[3] = {c[0], c[1], c[2]};
                        nc[fs.nAxis] += fs.nSign;
                        if (!brickOcc(nc[0], nc[1], nc[2])) {
                            mask[v][u] = 1u;
                            any = true;
                        }
                    }
                }
                if (!any) continue;

                // Greedy 2D rectangle merge on the 4x4 slice mask.
                const float planeCoord = bmin[fs.nAxis] + static_cast<float>(slice + (fs.nSign > 0 ? 1 : 0)) * vox;
                for (int v = 0; v < 4 && !triBudgetFull(); ++v) {
                    for (int u = 0; u < 4 && !triBudgetFull(); ++u) {
                        if (!mask[v][u]) continue;
                        int w = 1;
                        while (u + w < 4 && mask[v][u + w]) ++w;
                        int h = 1;
                        while (v + h < 4) {
                            bool rowOk = true;
                            for (int k = 0; k < w; ++k) {
                                if (!mask[v + h][u + k]) { rowOk = false; break; }
                            }
                            if (!rowOk) break;
                            ++h;
                        }
                        for (int dv = 0; dv < h; ++dv) {
                            for (int du = 0; du < w; ++du) mask[v + dv][u + du] = 0u;
                        }

                        const float u0 = bmin[fs.uAxis] + static_cast<float>(u) * vox;
                        const float u1 = bmin[fs.uAxis] + static_cast<float>(u + w) * vox;
                        const float v0 = bmin[fs.vAxis] + static_cast<float>(v) * vox;
                        const float v1 = bmin[fs.vAxis] + static_cast<float>(v + h) * vox;

                        auto corner = [&](float uc, float vc) -> bromath::Vec3 {
                            float p[3];
                            p[fs.nAxis] = planeCoord;
                            p[fs.uAxis] = uc;
                            p[fs.vAxis] = vc;
                            return toWorld(p[0], p[1], p[2]);
                        };
                        emitQuad(corner(u0, v0), corner(u1, v0), corner(u1, v1), corner(u0, v1), wn);
                    }
                }
            }
        }
    }

    void walkNode(uint32_t nodeRef, uint32_t depth, const float bmin[3], float size) {
        if (triBudgetFull()) return;
        const auto& nodes = pool.nodes();
        const auto& children = pool.children();
        const auto& bricks = pool.bricks();

        const uint32_t cur = pool.resolveChildRef(nodeRef, tick);
        if (cur == bromesh::kDagNullNode || cur >= nodes.size()) return;

        const bromesh::DagNode& n = nodes[cur];
        if ((bromesh::dag_pack::flagsOf(n) & bromesh::kDagFlagUniformCarve) != 0u) return;

        if (worldFilter) {
            const bromath::AABB3 box = cellWorldBox(bmin, size);
            if (!bromath::aintersects(box, *worldFilter)) return;
        }

        const uint32_t solidMask = bromesh::dag_pack::solidMaskOf(n);
        if (solidMask == 0u) return;
        const uint32_t validMask = bromesh::dag_pack::validMaskOf(n);
        const uint32_t leafMask = bromesh::dag_pack::leafMaskOf(n);
        const float half = size * 0.5f;

        for (uint32_t oct = 0; oct < 8u && !triBudgetFull(); ++oct) {
            const uint32_t bit = 1u << oct;
            if ((solidMask & bit) == 0u) continue;
            const uint32_t below = validMask & (bit - 1u);
            const uint32_t childIdx = n.childBase + bromesh::dag_pack::popcount8(below);
            if (childIdx >= children.size()) continue;

            const uint32_t ref = pool.resolveChildRef(children[childIdx], tick);
            if (ref == bromesh::kDagNullNode) continue;

            const float cmin[3] = {
                bmin[0] + ((oct & 1u) ? half : 0.0f),
                bmin[1] + ((oct & 2u) ? half : 0.0f),
                bmin[2] + ((oct & 4u) ? half : 0.0f),
            };
            if ((leafMask & bit) != 0u) {
                if (ref < bricks.size()) {
                    if (!worldFilter || bromath::aintersects(cellWorldBox(cmin, half), *worldFilter)) {
                        emitBrick(bricks[ref], cmin, half);
                    }
                }
            } else if (depth + 1u < reg.maxDepth) {
                walkNode(ref, depth + 1u, cmin, half);
            }
        }
    }
};

void extractSingleRegion(const bromesh::VoxelDagPool& pool, uint32_t animTick, const VoxelRegion& reg,
                         const bromath::AABB3* worldFilter, size_t maxTriangles,
                         bromesh::MeshData& outWorldMesh) {
    if (maxTriangles > 0 && (outWorldMesh.indices.size() / 3) >= maxTriangles) return;
    if ((reg.flags & kVoxelRegionEnabled) == 0u) return;
    if ((reg.flags & kVoxelRegionFoliage) != 0u) return;
    if (reg.rootNode == bromesh::kDagNullNode) return;
    const float ext = reg.extent();
    if (!(ext > 1e-4f)) return;

    if (worldFilter) {
        const auto cb = reg.contentWorldBounds();
        const bromath::AABB3 rb = cb ? *cb : reg.worldBounds();
        if (!bromath::aintersects(rb, *worldFilter)) return;
    }

    RegionExtractCtx ctx{pool, reg, worldFilter, maxTriangles, animTick + reg.animTickOffset,
                         {0.0, 0.0, 0.0},
                         {reg.right[0], reg.right[1], reg.right[2]},
                         {reg.up[0], reg.up[1], reg.up[2]},
                         {reg.forward[0], reg.forward[1], reg.forward[2]},
                         ext,
                         false,
                         outWorldMesh};
    reg.originWorld(ctx.orgW);
    const float det = bromath::vdot(ctx.rAxis, bromath::vcross(ctx.uAxis, ctx.fAxis));
    ctx.flipWinding = (det < 0.0f);

    const float rootMin[3] = {0.0f, 0.0f, 0.0f};
    ctx.walkNode(reg.rootNode, 0u, rootMin, 1.0f);
}

}  // namespace

void VoxelWorldNode::extractBoundaryMesh(const bromath::AABB3* worldFilter, size_t maxTriangles,
                                         bromesh::MeshData& outWorldMesh) const {
    if (regions_.empty()) return;

    for (const VoxelRegion& reg : regions_) {
        if (maxTriangles > 0 && (outWorldMesh.indices.size() / 3) >= maxTriangles) break;
        extractSingleRegion(pool_, animTick_, reg, worldFilter, maxTriangles, outWorldMesh);
    }
}

bool VoxelWorldNode::extractRegionBoundaryMesh(uint32_t regionId, const bromath::AABB3* worldFilter,
                                               size_t maxTriangles,
                                               bromesh::MeshData& outWorldMesh) const {
    const VoxelRegion* reg = findRegion(regionId);
    if (!reg) return false;
    extractSingleRegion(pool_, animTick_, *reg, worldFilter, maxTriangles, outWorldMesh);
    return true;
}

}  // namespace bro::scene
