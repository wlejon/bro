#include "scene/nodes/voxel_world_node.h"

#include "render/vulkan_compute.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace bro::scene {

namespace {

void normalizeAxis(float v[3], float fx, float fy, float fz) noexcept {
    const double len2 = static_cast<double>(v[0]) * v[0] +
                        static_cast<double>(v[1]) * v[1] +
                        static_cast<double>(v[2]) * v[2];
    if (len2 > 1e-12) {
        const double inv = 1.0 / std::sqrt(len2);
        v[0] = static_cast<float>(v[0] * inv);
        v[1] = static_cast<float>(v[1] * inv);
        v[2] = static_cast<float>(v[2] * inv);
    } else {
        v[0] = fx;
        v[1] = fy;
        v[2] = fz;
    }
}

template <typename T>
bool uploadArrayBuffer(render::VulkanCompute& compute,
                       std::shared_ptr<render::ComputeBuffer>& dst,
                       const std::vector<T>& src,
                       std::string* err) {
    const VkDeviceSize byteSize = src.empty()
        ? VkDeviceSize{64}
        : static_cast<VkDeviceSize>(src.size() * sizeof(T));
    if (!dst || dst->size() < byteSize) {
        dst = compute.createBuffer(byteSize, err);
        if (!dst) return false;
    }
    if (src.empty()) {
        const uint8_t zero[64] = {};
        return compute.write(*dst, 0, zero, sizeof(zero));
    }
    return compute.write(*dst, 0, src.data(), byteSize);
}

// A paged pool array, its pages gathered into one copy.
template <typename T>
bool uploadArrayBuffer(render::VulkanCompute& compute,
                       std::shared_ptr<render::ComputeBuffer>& dst,
                       const bromesh::VoxelDagPool::Paged<T>& src,
                       std::string* err) {
    const VkDeviceSize byteSize = src.empty()
        ? VkDeviceSize{64}
        : static_cast<VkDeviceSize>(src.size() * sizeof(T));
    if (!dst || dst->size() < byteSize) {
        dst = compute.createBuffer(byteSize, err);
        if (!dst) return false;
    }
    if (src.empty()) {
        const uint8_t zero[64] = {};
        return compute.write(*dst, 0, zero, sizeof(zero));
    }
    return compute.write(*dst, 0, byteSize, [&](uint8_t* out) {
        for (size_t p = 0; p < src.pageCount(); ++p) {
            const size_t n = src.pageSize(p) * sizeof(T);
            std::memcpy(out, src.page(p), n);
            out += n;
        }
    });
}

}  // namespace

void VoxelRegion::originWorld(double out[3]) const noexcept {
    const double half = 0.5 * static_cast<double>(extent());
    for (int k = 0; k < 3; ++k) {
        out[k] = center[k] - half * (static_cast<double>(right[k]) +
                                     static_cast<double>(up[k]) +
                                     static_cast<double>(forward[k]));
    }
}

bromath::AABB3 VoxelRegion::worldBounds() const noexcept {
    const float half = 0.5f * extent();
    float rx = half * (std::abs(right[0]) + std::abs(up[0]) + std::abs(forward[0]));
    float ry = half * (std::abs(right[1]) + std::abs(up[1]) + std::abs(forward[1]));
    float rz = half * (std::abs(right[2]) + std::abs(up[2]) + std::abs(forward[2]));
    const bromath::Vec3 c{
        static_cast<float>(center[0]),
        static_cast<float>(center[1]),
        static_cast<float>(center[2]),
    };
    const bromath::Vec3 ext{rx, ry, rz};
    return bromath::AABB3{c - ext, c + ext};
}

std::optional<bromath::AABB3> VoxelRegion::contentWorldBounds() const noexcept {
    if (contentMin[0] > contentMax[0] || contentMin[1] > contentMax[1] || contentMin[2] > contentMax[2]) {
        return std::nullopt;
    }
    double origin[3] = {};
    originWorld(origin);
    const float ext = extent();
    bromath::AABB3 box = bromath::aempty3();
    for (int k = 0; k < 8; ++k) {
        const float u = ((k & 1) ? contentMax[0] : contentMin[0]) * ext;
        const float v = ((k & 2) ? contentMax[1] : contentMin[1]) * ext;
        const float w = ((k & 4) ? contentMax[2] : contentMin[2]) * ext;
        const bromath::Vec3 p{
            static_cast<float>(origin[0] + right[0] * u + up[0] * v + forward[0] * w),
            static_cast<float>(origin[1] + right[1] * u + up[1] * v + forward[1] * w),
            static_cast<float>(origin[2] + right[2] * u + up[2] * v + forward[2] * w),
        };
        box = bromath::amerge(box, bromath::AABB3{p, p});
    }
    return box;
}

GpuVoxelRegion VoxelRegion::packGpu(const double eye[3]) const noexcept {
    double origin[3] = {};
    originWorld(origin);
    GpuVoxelRegion gpu;
    gpu.r0[0] = static_cast<float>(origin[0] - eye[0]);
    gpu.r0[1] = static_cast<float>(origin[1] - eye[1]);
    gpu.r0[2] = static_cast<float>(origin[2] - eye[2]);
    gpu.r0[3] = extent();

    gpu.r1[0] = right[0];
    gpu.r1[1] = right[1];
    gpu.r1[2] = right[2];
    gpu.r1[3] = voxelSize;

    gpu.r2[0] = up[0];
    gpu.r2[1] = up[1];
    gpu.r2[2] = up[2];
    gpu.r2[3] = maxDist;

    gpu.r3[0] = forward[0];
    gpu.r3[1] = forward[1];
    gpu.r3[2] = forward[2];
    gpu.r3[3] = fadeStart;

    const uint32_t minDistM = static_cast<uint32_t>(
        std::clamp(std::llround(static_cast<double>(minDist)), 0LL, static_cast<long long>(kVoxelMaxMinDist)));
    gpu.rootNode = rootNode;
    gpu.maxDepth = (maxDepth & 0x1Fu) | (minDistM << 5u);
    gpu.flags = flags;
    gpu.animTickOffset = animTickOffset;

    // Rounded outward, so the box always holds what was placed.
    const auto lo = [](float v) {
        return static_cast<uint32_t>(std::clamp(std::floor(v * 65535.0f), 0.0f, 65535.0f));
    };
    const auto hi = [](float v) {
        return static_cast<uint32_t>(std::clamp(std::ceil(v * 65535.0f), 0.0f, 65535.0f));
    };
    const bool empty = contentMin[0] > contentMax[0] || contentMin[1] > contentMax[1] ||
                       contentMin[2] > contentMax[2];
    if (empty) {
        gpu.content[0] = 0xFFFFFFFFu;
        gpu.content[1] = 0x0000FFFFu;
        gpu.content[2] = 0u;
    } else {
        gpu.content[0] = lo(contentMin[0]) | (lo(contentMin[1]) << 16u);
        gpu.content[1] = lo(contentMin[2]) | (hi(contentMax[0]) << 16u);
        gpu.content[2] = hi(contentMax[1]) | (hi(contentMax[2]) << 16u);
    }
    const float nearEnd = minFadeEnd > minDist ? minFadeEnd : minDist * 1.35f;
    std::memcpy(&gpu.content[3], &nearEnd, sizeof(float));

    if (plantTrunk > 0.0f && plantHeight > 0.0f) {
        const float ext = std::max(extent(), 1e-6f);
        const float rel[3] = {static_cast<float>(plantRoot[0] - origin[0]),
                              static_cast<float>(plantRoot[1] - origin[1]),
                              static_cast<float>(plantRoot[2] - origin[2])};
        gpu.plant[0] = (rel[0] * right[0] + rel[1] * right[1] + rel[2] * right[2]) / ext;
        gpu.plant[1] = (rel[0] * up[0] + rel[1] * up[1] + rel[2] * up[2]) / ext;
        gpu.plant[2] = (rel[0] * forward[0] + rel[1] * forward[1] + rel[2] * forward[2]) / ext;
        gpu.plant[3] = plantHeight;
        gpu.trunk[0] = plantTrunk;
        gpu.trunk[1] = plantScale;
    }
    return gpu;
}

void VoxelRegion::growContent(int ix, int iy, int iz, uint32_t targetDepth,
                              const float* lo, const float* hi) noexcept {
    const float cell = 1.0f / static_cast<float>(1u << std::min(targetDepth, 16u));
    const int c[3] = {ix, iy, iz};
    for (int k = 0; k < 3; ++k) {
        const float a = static_cast<float>(c[k]) * cell;
        const float l = std::clamp(a + (lo ? lo[k] : 0.0f) * cell, 0.0f, 1.0f);
        const float h = std::clamp(a + (hi ? hi[k] : 1.0f) * cell, 0.0f, 1.0f);
        contentMin[k] = std::min(contentMin[k], l);
        contentMax[k] = std::max(contentMax[k], h);
    }
}

void VoxelRegion::setContentEmpty() noexcept {
    for (int k = 0; k < 3; ++k) {
        contentMin[k] = 1.0f;
        contentMax[k] = 0.0f;
    }
}

void VoxelRegion::setContentFull() noexcept {
    for (int k = 0; k < 3; ++k) {
        contentMin[k] = 0.0f;
        contentMax[k] = 1.0f;
    }
}

VoxelWorldNode::VoxelWorldNode(const std::string& name) : SceneNode(name) {}

void VoxelWorldNode::setRoot(VoxelRegion& region, uint32_t rootNode) {
    if (rootNode != region.rootNode) {
        pool_.retain(rootNode, false);
        pool_.release(region.rootNode, false);
        region.rootNode = rootNode;
    }
    pool_.sweep();
}

uint32_t VoxelWorldNode::addRegion(const VoxelRegion& spec) {
    VoxelRegion reg = spec;
    reg.id = nextRegionId_++;
    reg.voxelSize = reg.voxelSize > 1e-5f ? reg.voxelSize : 1.0f;
    reg.maxDepth = std::clamp(reg.maxDepth, 1u, 16u);
    normalizeAxis(reg.right, 1.0f, 0.0f, 0.0f);
    normalizeAxis(reg.up, 0.0f, 1.0f, 0.0f);
    normalizeAxis(reg.forward, 0.0f, 0.0f, 1.0f);
    if (reg.rootNode == bromesh::kDagNullNode) {
        reg.setContentEmpty();
    } else {
        reg.setContentFull();
        pool_.retain(reg.rootNode, false);
    }
    refreshCarveFlag(reg);
    reg.generation = ++regionsGen_;
    regions_.push_back(reg);
    bumpChangeGeneration();
    return reg.id;
}

VoxelRegion* VoxelWorldNode::findRegion(uint32_t regionId) noexcept {
    for (auto& r : regions_) {
        if (r.id == regionId) return &r;
    }
    return nullptr;
}

const VoxelRegion* VoxelWorldNode::findRegion(uint32_t regionId) const noexcept {
    for (const auto& r : regions_) {
        if (r.id == regionId) return &r;
    }
    return nullptr;
}

bool VoxelWorldNode::updateRegion(uint32_t regionId, const VoxelRegion& spec) {
    VoxelRegion* reg = findRegion(regionId);
    if (!reg) return false;
    const uint32_t oldRoot = reg->rootNode;
    const uint32_t keepRoot = spec.rootNode != bromesh::kDagNullNode ? spec.rootNode : oldRoot;
    const bool newRoot = keepRoot != oldRoot;
    float keepMin[3], keepMax[3];
    std::memcpy(keepMin, reg->contentMin, sizeof(keepMin));
    std::memcpy(keepMax, reg->contentMax, sizeof(keepMax));
    *reg = spec;
    reg->id = regionId;
    reg->rootNode = oldRoot;
    setRoot(*reg, keepRoot);
    // Placements are kept in lattice units, so the bounds hold across a move
    // or a new voxel size; a root swapped in from outside may fill the box.
    std::memcpy(reg->contentMin, keepMin, sizeof(keepMin));
    std::memcpy(reg->contentMax, keepMax, sizeof(keepMax));
    if (newRoot) reg->setContentFull();
    reg->voxelSize = reg->voxelSize > 1e-5f ? reg->voxelSize : 1.0f;
    reg->maxDepth = std::clamp(reg->maxDepth, 1u, 16u);
    normalizeAxis(reg->right, 1.0f, 0.0f, 0.0f);
    normalizeAxis(reg->up, 0.0f, 1.0f, 0.0f);
    normalizeAxis(reg->forward, 0.0f, 0.0f, 1.0f);
    refreshCarveFlag(*reg);
    reg->generation = ++regionsGen_;
    bumpChangeGeneration();
    return true;
}

bool VoxelWorldNode::setRegionRoot(uint32_t regionId, uint32_t rootNode) {
    VoxelRegion* reg = findRegion(regionId);
    if (!reg) return false;
    setRoot(*reg, rootNode);
    if (rootNode == bromesh::kDagNullNode) {
        reg->setContentEmpty();
    } else {
        reg->setContentFull();
    }
    refreshCarveFlag(*reg);
    reg->generation = ++regionsGen_;
    bumpChangeGeneration();
    return true;
}

bool VoxelWorldNode::removeRegion(uint32_t regionId) {
    const auto it = std::find_if(regions_.begin(), regions_.end(),
                                 [regionId](const VoxelRegion& r) { return r.id == regionId; });
    if (it == regions_.end()) return false;
    pool_.release(it->rootNode, false);
    regions_.erase(it);
    ++regionsGen_;
    bumpChangeGeneration();
    return true;
}

bool VoxelWorldNode::hasRenderableRegions() const noexcept {
    for (const auto& r : regions_) {
        if ((r.flags & kVoxelRegionEnabled) != 0u && r.rootNode != bromesh::kDagNullNode) {
            return true;
        }
    }
    return false;
}

void VoxelWorldNode::refreshCarveFlag(VoxelRegion& region) noexcept {
    bool hasCarve = false;
    if (region.rootNode != bromesh::kDagNullNode && region.rootNode < pool_.nodes().size()) {
        hasCarve = bromesh::dag_pack::carveMaskOf(pool_.nodes()[region.rootNode]) != 0u;
    }
    if (hasCarve) {
        region.flags |= kVoxelRegionHasCarve;
    } else {
        region.flags &= ~kVoxelRegionHasCarve;
    }
}

bool VoxelWorldNode::placeSubtree(uint32_t regionId, int ix, int iy, int iz,
                                  uint32_t childRef, bool isLeaf, uint32_t targetDepth) {
    VoxelRegion* reg = findRegion(regionId);
    if (!reg) return false;
    setRoot(*reg, pool_.setSubtreeAt(
        reg->rootNode,
        static_cast<int>(reg->maxDepth),
        static_cast<int>(targetDepth),
        ix, iy, iz,
        childRef,
        isLeaf));
    auto subtreeHasCarve = [&](uint32_t ref, bool leaf) -> bool {
        if (ref == bromesh::kDagNullNode || (ref & bromesh::kDagAnimBit) != 0u) return false;
        if (leaf) {
            if (ref >= pool_.bricks().size()) return false;
            const auto& b = pool_.bricks()[ref];
            return b.carveLo != 0u || b.carveHi != 0u;
        }
        if (ref >= pool_.nodes().size()) return false;
        const uint32_t m = pool_.nodes()[ref].masks;
        return ((m >> 8u) & 0xFFu) != 0u || (((m >> 24u) & 0xFFu) & bromesh::kDagFlagUniformCarve) != 0u;
    };
    float lo[3], hi[3];
    if (pool_.solidBounds(childRef, isLeaf, lo, hi)) {
        reg->growContent(ix, iy, iz, targetDepth, lo, hi);
    } else if (subtreeHasCarve(childRef, isLeaf)) {
        reg->growContent(ix, iy, iz, targetDepth);
    }
    refreshCarveFlag(*reg);
    reg->generation = ++regionsGen_;
    bumpChangeGeneration();
    notifyEdit(*reg, ix, iy, iz, targetDepth, childRef == bromesh::kDagNullNode || subtreeHasCarve(childRef, isLeaf));
    return true;
}

bool VoxelWorldNode::placeSubtreesBatch(uint32_t regionId,
                                        std::span<const bromesh::DagPlacement> placements,
                                        uint32_t targetDepth) {
    VoxelRegion* reg = findRegion(regionId);
    if (!reg) return false;
    std::vector<bromesh::DagPlacement> copy(placements.begin(), placements.end());
    setRoot(*reg, pool_.setSubtreesBatch(
        reg->rootNode,
        static_cast<int>(targetDepth),
        copy));
    auto subtreeHasCarve = [&](uint32_t ref, bool leaf) -> bool {
        if (ref == bromesh::kDagNullNode || (ref & bromesh::kDagAnimBit) != 0u) return false;
        if (leaf) {
            if (ref >= pool_.bricks().size()) return false;
            const auto& b = pool_.bricks()[ref];
            return b.carveLo != 0u || b.carveHi != 0u;
        }
        if (ref >= pool_.nodes().size()) return false;
        const uint32_t m = pool_.nodes()[ref].masks;
        return ((m >> 8u) & 0xFFu) != 0u || (((m >> 24u) & 0xFFu) & bromesh::kDagFlagUniformCarve) != 0u;
    };
    // What each placed subtree fills, found once a subtree (a batch places
    // one archetype many times).
    struct Fill { bool any; float lo[3], hi[3]; };
    std::unordered_map<uint64_t, Fill> fills;
    for (const bromesh::DagPlacement& p : placements) {
        if (p.childRef == bromesh::kDagNullNode) continue;
        const uint64_t key = (static_cast<uint64_t>(p.childRef) << 1u) | (p.isLeaf ? 1u : 0u);
        auto [it, fresh] = fills.try_emplace(key);
        Fill& f = it->second;
        if (fresh) {
            f.any = pool_.solidBounds(p.childRef, p.isLeaf, f.lo, f.hi);
            if (!f.any && subtreeHasCarve(p.childRef, p.isLeaf)) {
                f.any = true;
                f.lo[0] = f.lo[1] = f.lo[2] = 0.0f;
                f.hi[0] = f.hi[1] = f.hi[2] = 1.0f;
            }
        }
        if (f.any) reg->growContent(p.ix, p.iy, p.iz, targetDepth, f.lo, f.hi);
    }
    refreshCarveFlag(*reg);
    reg->generation = ++regionsGen_;
    bumpChangeGeneration();
    if (!placements.empty() && !editListeners_.empty()) {
        const auto& p0 = placements[0];
        notifyEdit(*reg, p0.ix, p0.iy, p0.iz, targetDepth,
                   p0.childRef == bromesh::kDagNullNode || subtreeHasCarve(p0.childRef, p0.isLeaf));
    }
    return true;
}

bool VoxelWorldNode::placeAnimatedSubtree(uint32_t regionId, int ix, int iy, int iz,
                                          uint32_t clipIndex, uint32_t phaseOffset,
                                          bool isLeaf, uint32_t targetDepth) {
    const uint32_t animRef = pool_.makeAnimChildRef(clipIndex, phaseOffset);
    return placeSubtree(regionId, ix, iy, iz, animRef, isLeaf, targetDepth);
}

bool VoxelWorldNode::stampCarveAndSolid(uint32_t regionId, int ix, int iy, int iz,
                                        uint32_t carveRef, bool carveIsLeaf,
                                        uint32_t solidRef, bool solidIsLeaf,
                                        uint32_t targetDepth) {
    VoxelRegion* reg = findRegion(regionId);
    if (!reg) return false;
    const uint32_t carveNode = (carveIsLeaf && carveRef != bromesh::kDagNullNode)
        ? pool_.wrapBrickAsNode(carveRef)
        : carveRef;
    const uint32_t solidNode = (solidIsLeaf && solidRef != bromesh::kDagNullNode)
        ? pool_.wrapBrickAsNode(solidRef)
        : solidRef;
    setRoot(*reg, pool_.stampPairAt(
        reg->rootNode,
        static_cast<int>(reg->maxDepth),
        static_cast<int>(targetDepth),
        ix, iy, iz,
        carveNode,
        solidNode));
    reg->growContent(ix, iy, iz, targetDepth);
    refreshCarveFlag(*reg);
    reg->generation = ++regionsGen_;
    bumpChangeGeneration();
    notifyEdit(*reg, ix, iy, iz, targetDepth, carveRef != bromesh::kDagNullNode);
    return true;
}

bool VoxelWorldNode::clearCell(uint32_t regionId, int ix, int iy, int iz, uint32_t targetDepth) {
    return placeSubtree(regionId, ix, iy, iz, bromesh::kDagNullNode, false, targetDepth);
}

uint32_t VoxelWorldNode::addEditListener(EditCallback cb) {
    if (!cb) return 0;
    const uint32_t id = nextEditListenerId_++;
    editListeners_.emplace_back(id, std::move(cb));
    return id;
}

void VoxelWorldNode::removeEditListener(uint32_t listenerId) {
    editListeners_.erase(
        std::remove_if(editListeners_.begin(), editListeners_.end(),
                       [listenerId](const auto& p) { return p.first == listenerId; }),
        editListeners_.end());
}

void VoxelWorldNode::notifyEdit(const VoxelRegion& reg, int ix, int iy, int iz,
                                uint32_t targetDepth, bool isCarve) const {
    if (editListeners_.empty()) return;
    const float ext = reg.extent();
    const float cells = static_cast<float>(1u << std::min<uint32_t>(targetDepth, 16u));
    const float cellSize = ext / std::max(1.0f, cells);
    const float lx = (static_cast<float>(ix) + 0.5f) * cellSize - 0.5f * ext;
    const float ly = (static_cast<float>(iy) + 0.5f) * cellSize - 0.5f * ext;
    const float lz = (static_cast<float>(iz) + 0.5f) * cellSize - 0.5f * ext;
    const float wp[3] = {
        static_cast<float>(reg.center[0]) + reg.right[0] * lx + reg.up[0] * ly + reg.forward[0] * lz,
        static_cast<float>(reg.center[1]) + reg.right[1] * lx + reg.up[1] * ly + reg.forward[1] * lz,
        static_cast<float>(reg.center[2]) + reg.right[2] * lx + reg.up[2] * ly + reg.forward[2] * lz,
    };
    const auto listenersCopy = editListeners_;
    for (const auto& [_, cb] : listenersCopy) {
        if (cb) cb(reg.id, wp, cellSize, isCarve);
    }
}

void VoxelWorldNode::onTick(float dtSec) {
    if (!autoAnimate_ || animFps_ <= 0.0f || dtSec <= 0.0f) return;
    animAccum_ += static_cast<double>(dtSec) * static_cast<double>(animFps_);
    if (animAccum_ >= 1.0) {
        const uint32_t adv = static_cast<uint32_t>(animAccum_);
        animAccum_ -= static_cast<double>(adv);
        animTick_ += adv;
    }
}

bool VoxelWorldNode::syncBuffers(render::VulkanCompute& compute, std::string* err) {
    if (!compute.available()) {
        if (err) *err = "VulkanCompute not available";
        return false;
    }

    const uint64_t poolGen = pool_.generation();
    if (shared_.syncedPoolGen != poolGen || !shared_.nodes) {
        if (!uploadArrayBuffer(compute, shared_.nodes, pool_.nodes(), err) ||
            !uploadArrayBuffer(compute, shared_.children, pool_.children(), err) ||
            !uploadArrayBuffer(compute, shared_.bricks, pool_.bricks(), err) ||
            !uploadArrayBuffer(compute, shared_.attrs, pool_.attrs(), err) ||
            !uploadArrayBuffer(compute, shared_.animClips, pool_.animClips(), err) ||
            !uploadArrayBuffer(compute, shared_.animFrames, pool_.animFrames(), err)) {
            return false;
        }
        shared_.syncedPoolGen = poolGen;
    }

    if (shared_.syncedRegionsGen != regionsGen_ || !shared_.regions) {
        const double zeroEye[3] = {0.0, 0.0, 0.0};
        std::vector<GpuVoxelRegion> gpuRegs;
        gpuRegs.reserve(regions_.size());
        for (const VoxelRegion& r : regions_) {
            if ((r.flags & kVoxelRegionEnabled) == 0u || r.rootNode == bromesh::kDagNullNode) continue;
            gpuRegs.push_back(r.packGpu(zeroEye));
        }
        if (!uploadArrayBuffer(compute, shared_.regions, gpuRegs, err)) return false;
        shared_.regionCount = static_cast<uint32_t>(gpuRegs.size());
        shared_.syncedRegionsGen = regionsGen_;
    }

    compute.flush();
    return true;
}

std::optional<bromath::AABB3> VoxelWorldNode::worldBounds() const {
    bromath::AABB3 bounds;
    bool any = false;
    for (const VoxelRegion& r : regions_) {
        if ((r.flags & kVoxelRegionEnabled) == 0u || r.rootNode == bromesh::kDagNullNode) continue;
        const bromath::AABB3 rb = r.worldBounds();
        if (!any) {
            bounds = rb;
            any = true;
        } else {
            bounds.min.x = std::min(bounds.min.x, rb.min.x);
            bounds.min.y = std::min(bounds.min.y, rb.min.y);
            bounds.min.z = std::min(bounds.min.z, rb.min.z);
            bounds.max.x = std::max(bounds.max.x, rb.max.x);
            bounds.max.y = std::max(bounds.max.y, rb.max.y);
            bounds.max.z = std::max(bounds.max.z, rb.max.z);
        }
    }
    if (!any) return std::nullopt;
    return bounds;
}

}  // namespace bro::scene
