#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_aside.h"

#include "render/vulkan_compute.h"
#include "scene/gpu_upload_stats.h"
#include "scene/nodes/skinned_mesh_node.h"
#include "util/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

uint16_t halfOf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    const int32_t e = static_cast<int32_t>((x >> 23) & 0xffu) - 127 + 15;
    uint32_t m = x & 0x7fffffu;
    if (((x >> 23) & 0xffu) == 0xffu) return static_cast<uint16_t>(sign | 0x7c00u | (m ? 0x200u : 0u));
    if (e >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
    if (e <= 0) {
        if (e < -10) return static_cast<uint16_t>(sign);
        m |= 0x800000u;
        const uint32_t shift = static_cast<uint32_t>(14 - e);
        return static_cast<uint16_t>(sign | ((m + (1u << (shift - 1))) >> shift));
    }
    const uint32_t h = sign | (static_cast<uint32_t>(e) << 10) | (m >> 13);
    return static_cast<uint16_t>(h + ((m >> 12) & 1u));   // round half up into the exponent if it carries
}

// A data slot's floats as the slot's encoding stores them (the unorm ones
// clamped to 0..1): `src` itself for Float32, else `storage`'s bytes.
const void* encodeTexels(const float* src, size_t floats, MeshNode::UserTexture::Encoding enc,
                         std::vector<uint8_t>& storage) {
    using Enc = MeshNode::UserTexture::Encoding;
    if (enc == Enc::Float32) return src;
    const size_t bytes = static_cast<size_t>(MeshNode::encodingBytes(enc));
    storage.resize(floats * bytes);
    for (size_t i = 0; i < floats; ++i) {
        const float c = std::clamp(src[i], 0.0f, 1.0f);
        if (enc == Enc::Unorm8) {
            storage[i] = static_cast<uint8_t>(std::lround(c * 255.0f));
        } else {
            const uint16_t v = enc == Enc::Unorm16 ? static_cast<uint16_t>(std::lround(c * 65535.0f)) : halfOf(src[i]);
            std::memcpy(&storage[i * 2], &v, 2);
        }
    }
    return storage.data();
}

struct alignas(16) PackedVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float color[4];
    float tangent[4];
};
static_assert(sizeof(PackedVertex) == SceneGpuResources::kVertexStride);

std::vector<PackedVertex> packVertices(const bromesh::MeshData& mesh) {
    const size_t vc = mesh.vertexCount();
    std::vector<PackedVertex> out(vc);
    for (size_t i = 0; i < vc; ++i) {
        PackedVertex& v = out[i];
        std::memcpy(v.pos, &mesh.positions[3 * i], sizeof(v.pos));
        if (mesh.hasNormals()) {
            std::memcpy(v.normal, &mesh.normals[3 * i], sizeof(v.normal));
        } else {
            v.normal[0] = 0.0f; v.normal[1] = 1.0f; v.normal[2] = 0.0f;
        }
        if (mesh.hasUVs()) {
            std::memcpy(v.uv, &mesh.uvs[2 * i], sizeof(v.uv));
        } else {
            v.uv[0] = v.uv[1] = 0.0f;
        }
        if (mesh.hasColors()) {
            std::memcpy(v.color, &mesh.colors[4 * i], sizeof(v.color));
        } else {
            v.color[0] = v.color[1] = v.color[2] = v.color[3] = 1.0f;
        }
        if (mesh.hasTangents()) {
            std::memcpy(v.tangent, &mesh.tangents[4 * i], sizeof(v.tangent));
        } else {
            v.tangent[0] = 1.0f; v.tangent[1] = 0.0f; v.tangent[2] = 0.0f; v.tangent[3] = 1.0f;
        }
    }
    return out;
}

uint32_t mipCount(int w, int h, int d) {
    return static_cast<uint32_t>(std::floor(std::log2(std::max({w, h, d})))) + 1;
}

}  // namespace

template <typename Map, typename Destroy>
void SceneGpuResources::eraseNode(Map& map, uint32_t id, Destroy&& destroy) {
    auto it = map.lower_bound(key(id, 0));
    while (it != map.end() && (it->first >> 32) == id) {
        destroy(it->second);
        it = map.erase(it);
    }
}

void SceneGpuResources::destroy(GpuMesh& m) {
    // (With no ray world to ask, the list is let go of rather than grown.)
    {
        std::lock_guard<std::mutex> lock(freedMutex_);
        if (freedVertices_.size() >= 4096) freedVertices_.clear();
        if (m.vertices.isValid()) freedVertices_.push_back(m.vertices.buffer);
    }
    allocator_.destroyBuffer(m.vertices);
    allocator_.destroyBuffer(m.indices);
    allocator_.destroyBuffer(m.vegetation);
    allocator_.destroyBuffer(m.chunkIndices);
    m = GpuMesh{};
}

const GpuMesh* SceneGpuResources::repeated(uint32_t id, uint32_t slot, uint64_t generation,
                                           const bromesh::MeshData& data) {
    const size_t vc = data.vertexCount();
    return mesh(id, slot, generation, data,
                vc ? static_cast<uint32_t>(std::clamp<size_t>(kInstanceVertices / vc, 1, 256)) : 1);
}

const GpuMesh* SceneGpuResources::mesh(uint32_t id, uint32_t slot, uint64_t generation,
                                       const bromesh::MeshData& data, uint32_t copies) {
    if (data.empty()) return nullptr;
    if (auto it = meshes_.find(key(id, slot)); it != meshes_.end()) {
        const GpuMesh& held = it->second;
        if (held.generation == generation && held.copies == copies && held.vertices.isValid()) return &held;
    }
    if (aside::refuse()) return nullptr;
    GpuMesh& entry = meshes_[key(id, slot)];
    if (!upload(entry, generation, data, copies)) {
        LOG_ERROR("SceneGpuResources: Failed uploading mesh of node %u (%zu vertices)", id, data.vertexCount());
        meshes_.erase(key(id, slot));
        return nullptr;
    }
    return &entry;
}

const GpuMesh* SceneGpuResources::sharedMesh(const std::shared_ptr<const SharedGeometry>& geometry, bool chunked) {
    if (!geometry || geometry->mesh.empty()) return nullptr;
    if (auto it = shared_.find(geometry->generation); it != shared_.end()) {
        const GpuMesh& held = it->second.mesh;
        if (held.vertices.isValid() && (!chunked || held.chunksTried)) return &held;
    }
    if (aside::refuse()) return nullptr;
    Shared& s = shared_[geometry->generation];
    if (!s.mesh.vertices.isValid()) {
        if (!upload(s.mesh, geometry->generation, geometry->mesh)) {
            LOG_ERROR("SceneGpuResources: Failed uploading shared geometry (%zu vertices)", geometry->mesh.vertexCount());
            shared_.erase(geometry->generation);
            return nullptr;
        }
        s.owner = geometry;
    }
    if (chunked && !s.mesh.chunksTried) buildChunks(s.mesh, geometry->mesh);
    return &s.mesh;
}

void SceneGpuResources::pruneShared() {
    for (auto it = shared_.begin(); it != shared_.end();) {
        if (it->second.owner.expired()) {
            destroy(it->second.mesh);
            allocator_.destroyBuffer(it->second.skin);
            it = shared_.erase(it);
        } else {
            ++it;
        }
    }
}

bool SceneGpuResources::upload(GpuMesh& entry, uint64_t generation, const bromesh::MeshData& data, uint32_t copies) {
    destroy(entry);
    const size_t vc = data.vertexCount();
    std::vector<PackedVertex> vertices = packVertices(data);
    std::vector<uint32_t> sequential;
    const std::vector<uint32_t>* indices = &data.indices;
    if (data.indices.empty()) {
        sequential.resize(vc);
        for (uint32_t i = 0; i < vc; ++i) sequential[i] = i;
        indices = &sequential;
    }
    const size_t each = indices->size();
    std::vector<uint32_t> repeats;
    if (copies > 1) {
        vertices.resize(vc * copies);
        repeats.resize(each * copies);
        for (uint32_t c = 0; c < copies; ++c) {
            if (c) std::copy_n(vertices.begin(), vc, vertices.begin() + c * vc);
            for (size_t i = 0; i < each; ++i) repeats[c * each + i] = (*indices)[i] + static_cast<uint32_t>(c * vc);
        }
        indices = &repeats;
    }
    const size_t vegBytes = data.hasVegetation() ? data.vegetation.size() * sizeof(float) : 0;
    if (!allocator_.createVertexBuffer(vertices.size() * sizeof(PackedVertex), vertices.data(), entry.vertices) ||
        !allocator_.createIndexBuffer(indices->size() * sizeof(uint32_t), indices->data(), entry.indices) ||
        (vegBytes && !allocator_.createVertexBuffer(vegBytes, data.vegetation.data(), entry.vegetation))) {
        destroy(entry);
        return false;
    }
    entry.indexCount = static_cast<uint32_t>(each);
    entry.vertexCount = static_cast<uint32_t>(vc);
    entry.copies = copies;
    entry.generation = generation;
    noteMeshUpload(vertices.size() * sizeof(PackedVertex) + indices->size() * sizeof(uint32_t) + vegBytes);
    return true;
}

const GpuMesh* SceneGpuResources::chunked(uint32_t id, uint32_t slot, uint64_t generation,
                                          const bromesh::MeshData& data) {
    const GpuMesh* m = mesh(id, slot, generation, data);
    if (!m || m->chunksTried || aside::refuse()) return m;
    GpuMesh& entry = meshes_[key(id, slot)];
    buildChunks(entry, data);
    return &entry;
}

void SceneGpuResources::buildChunks(GpuMesh& entry, const bromesh::MeshData& data) {
    entry.chunksTried = true;
    const size_t vc = data.vertexCount();
    const size_t ic = data.indices.empty() ? vc : data.indices.size();
    const size_t tris = ic / 3;
    if (tris < kChunkMinTriangles || ic % 3 != 0) return;
    const auto index = [&](size_t i) { return data.indices.empty() ? static_cast<uint32_t>(i) : data.indices[i]; };
    const auto vertex = [&](uint32_t v) {
        return bromath::Vec3{data.positions[v * 3], data.positions[v * 3 + 1], data.positions[v * 3 + 2]};
    };

    // A grid over the mesh's two longest extents (a ground's or a wall's
    // plane), as many cells as chunks of about kChunkTriangles, each
    // triangle in the cell of its centroid; the cells in turn, a row's
    // back and forth, so neighbouring cells stay neighbouring runs.
    bromath::AABB3 box = bromath::aempty3();
    for (size_t v = 0; v < vc; ++v) box = bromath::aexpand(box, vertex(static_cast<uint32_t>(v)));
    const bromath::Vec3 ext = bromath::aextent(box);
    const float e[3] = {ext.x, ext.y, ext.z};
    int ax[3] = {0, 1, 2};
    std::sort(ax, ax + 3, [&](int a, int b) { return e[a] > e[b]; });
    const float ea = std::max(e[ax[0]], 1e-6f), eb = std::max(e[ax[1]], 1e-6f);
    const double cells = static_cast<double>(tris) / kChunkTriangles;
    const int na = std::clamp(static_cast<int>(std::lround(std::sqrt(cells * ea / eb))), 1, 256);
    const int nb = std::clamp(static_cast<int>(std::lround(cells / na)), 1, 256);
    const float lo[3] = {box.min.x, box.min.y, box.min.z};
    std::vector<uint32_t> cellOf(tris);
    std::vector<uint32_t> start(static_cast<size_t>(na) * nb + 1, 0);
    for (size_t t = 0; t < tris; ++t) {
        const bromath::Vec3 c = (vertex(index(3 * t)) + vertex(index(3 * t + 1)) + vertex(index(3 * t + 2))) * (1.0f / 3.0f);
        const float p[3] = {c.x, c.y, c.z};
        const int a = std::clamp(static_cast<int>((p[ax[0]] - lo[ax[0]]) / ea * na), 0, na - 1);
        int b = std::clamp(static_cast<int>((p[ax[1]] - lo[ax[1]]) / eb * nb), 0, nb - 1);
        if (a & 1) b = nb - 1 - b;
        cellOf[t] = static_cast<uint32_t>(a * nb + b);
        start[cellOf[t] + 1]++;
    }
    for (size_t c = 1; c < start.size(); ++c) start[c] += start[c - 1];
    std::vector<uint32_t> sorted(ic);
    std::vector<uint32_t> at(start.begin(), start.end() - 1);
    for (size_t t = 0; t < tris; ++t) {
        const uint32_t o = 3 * at[cellOf[t]]++;
        for (int k = 0; k < 3; ++k) sorted[o + k] = index(3 * t + k);
    }
    for (size_t c = 0; c + 1 < start.size(); ++c) {
        if (start[c + 1] == start[c]) continue;
        MeshChunk ch;
        ch.firstIndex = 3 * start[c];
        ch.indexCount = 3 * (start[c + 1] - start[c]);
        ch.bounds = bromath::aempty3();
        for (uint32_t i = ch.firstIndex; i < ch.firstIndex + ch.indexCount; ++i)
            ch.bounds = bromath::aexpand(ch.bounds, vertex(sorted[i]));
        entry.chunks.push_back(ch);
    }
    if (entry.chunks.size() < 2 ||
        !allocator_.createIndexBuffer(sorted.size() * sizeof(uint32_t), sorted.data(), entry.chunkIndices)) {
        entry.chunks.clear();
        return;
    }
    noteMeshUpload(sorted.size() * sizeof(uint32_t));
}

// How a slot's image is stored and sampled (see TextureSlot).
static TextureDesc textureDesc(TextureSlot slot) {
    TextureDesc desc{};
    switch (slot) {
    case TextureSlot::Sprite:
        desc.minFilter = desc.magFilter = VK_FILTER_NEAREST;
        [[fallthrough]];
    case TextureSlot::Html:
    case TextureSlot::Particle:
        desc.generateMipmaps = false;
        desc.enableAnisotropy = false;
        [[fallthrough]];
    case TextureSlot::DecalAlbedo:
    case TextureSlot::DecalEmission:
        desc.addressModeU = desc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        break;
    default:
        break;
    }
    // A picture of a colour is painted for a screen: it is sampled as linear light,
    // as the ray-traced light reads it (rt_common.bk).
    if (slot == TextureSlot::Particle || slot == TextureSlot::BaseColor) desc.format = VK_FORMAT_R8G8B8A8_SRGB;
    return desc;
}

const SceneVkImage* SceneGpuResources::texture(uint32_t id, TextureSlot slot, const NodeTexture& tex) {
    const uint64_t k = key(id, static_cast<uint32_t>(slot));
    if (tex.empty()) {
        auto it = textures_.find(k);
        if (it != textures_.end() && !aside::refuse()) {
            allocator_.destroyImage(it->second.image);
            textures_.erase(it);
        }
        return nullptr;
    }
    if (auto it = textures_.find(k);
        it != textures_.end() && it->second.generation == tex.generation && it->second.image.isValid()) {
        return &it->second.image;
    }
    if (aside::refuse()) return nullptr;
    Texture& entry = textures_[k];

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(tex.width) * tex.height * 4;
    if (entry.image.isValid() && entry.image.width == static_cast<uint32_t>(tex.width) &&
        entry.image.height == static_cast<uint32_t>(tex.height)) {
        // Same shape: rewrite in place (the upload stream orders it after the
        // frames already submitted that sample the old pixels).
        allocator_.uploadImage(entry.image, tex.rgba.data(), bytes, {}, entry.image.mipLevels > 1);
    } else {
        allocator_.destroyImage(entry.image);
        TextureDesc desc = textureDesc(slot);
        desc.width = static_cast<uint32_t>(tex.width);
        desc.height = static_cast<uint32_t>(tex.height);
        if (!allocator_.createTexture2D(tex.rgba.data(), desc, entry.image)) {
            LOG_ERROR("SceneGpuResources: Failed uploading a %dx%d texture of node %u", tex.width, tex.height, id);
            textures_.erase(k);
            return nullptr;
        }
    }
    entry.generation = tex.generation;
    noteTextureUpload(static_cast<size_t>(bytes));
    return &entry.image;
}

std::vector<uint8_t> SceneGpuResources::packSkin(const std::vector<uint16_t>& joints, const std::vector<float>& weights,
                                                  size_t vertexCount) {
    std::vector<uint8_t> bytes(vertexCount * kSkinStride, 0);
    for (size_t v = 0; v < vertexCount; ++v) {
        auto* dstJ = reinterpret_cast<uint16_t*>(bytes.data() + v * kSkinStride);
        auto* dstW = reinterpret_cast<float*>(bytes.data() + v * kSkinStride + 8);
        if (v * 4 + 3 < joints.size()) std::memcpy(dstJ, &joints[v * 4], 4 * sizeof(uint16_t));
        if (v * 4 + 3 < weights.size()) {
            std::memcpy(dstW, &weights[v * 4], 4 * sizeof(float));
        } else {
            dstW[0] = 1.0f;
        }
    }
    return bytes;
}

VkBuffer SceneGpuResources::skinAttributes(const SkinnedMeshNode& node, size_t vertexCount) {
    // Skinned geometry: one copy for every node drawing it, made with its mesh's.
    if (const SharedGeometry* source = node.skinSource()) {
        if (!sharedMesh(node.currentGeometryRef())) return VK_NULL_HANDLE;
        const auto held = shared_.find(source->generation);
        if (held != shared_.end() && held->second.skin.isValid()) return held->second.skin.buffer;
        if (aside::refuse()) return VK_NULL_HANDLE;
        Shared& s = shared_[source->generation];
        if (!s.skin.isValid()) {
            const std::vector<uint8_t> bytes = packSkin(source->skin.joints, source->skin.weights, vertexCount);
            if (!allocator_.createVertexBuffer(bytes.size(), bytes.data(), s.skin)) {
                LOG_ERROR("SceneGpuResources: Failed uploading a shared skin (%zu vertices)", vertexCount);
                return VK_NULL_HANDLE;
            }
        }
        return s.skin.buffer;
    }
    if (auto it = skins_.find(node.id()); it != skins_.end()) {
        const Skin& held = it->second;
        if (held.buffer.isValid() && held.generation == node.skinGeneration() && held.vertexCount == vertexCount)
            return held.buffer.buffer;
    }
    if (aside::refuse()) return VK_NULL_HANDLE;
    Skin& entry = skins_[node.id()];

    allocator_.destroyBuffer(entry.buffer);
    const std::vector<uint8_t> bytes = packSkin(node.skinJoints(), node.skinWeights(), vertexCount);
    if (!allocator_.createVertexBuffer(bytes.size(), bytes.data(), entry.buffer)) {
        LOG_ERROR("SceneGpuResources: Failed uploading the skin of node %u", node.id());
        skins_.erase(node.id());
        return VK_NULL_HANDLE;
    }
    entry.generation = node.skinGeneration();
    entry.vertexCount = vertexCount;
    return entry.buffer.buffer;
}

bool SceneGpuResources::createUserTexture(MeshNode::UserTexture& tex, UserTexture& out) {
    // An atlas slot's parts go atlas x atlas a layer (MeshNode::UserTexture::atlas).
    const uint32_t atlas = tex.source ? static_cast<uint32_t>(std::max(tex.atlas, 1)) : 1u;
    const uint32_t parts = tex.layers > 0 ? static_cast<uint32_t>(tex.layers) : 1;
    const uint32_t layers = (parts + atlas * atlas - 1) / (atlas * atlas);
    const uint32_t width = static_cast<uint32_t>(tex.w) * atlas, height = static_cast<uint32_t>(tex.h) * atlas;
    VkPhysicalDeviceProperties device{};
    vkGetPhysicalDeviceProperties(allocator_.device().physicalDevice(), &device);
    const VkPhysicalDeviceLimits& limits = device.limits;
    const uint32_t maxSide = tex.volume ? limits.maxImageDimension3D : limits.maxImageDimension2D;
    if ((tex.volume ? layers > limits.maxImageDimension3D : layers > limits.maxImageArrayLayers) ||
        width > maxSide || height > maxSide) {
        LOG_ERROR("SceneGpuResources: shader texture %s (%ux%u x %u) is past this GPU's limits (%u a side, %u layers)",
                  tex.name.c_str(), width, height, layers, maxSide, limits.maxImageArrayLayers);
        return false;
    }
    using Enc = MeshNode::UserTexture::Encoding;
    const int ci = tex.channels == 1 ? 0 : tex.channels == 2 ? 1 : 2;
    static constexpr VkFormat kFormats[4][3] = {
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM},
        {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16A16_UNORM},
        {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT},
    };
    const Enc enc = tex.encoding;
    const VkFormat format = kFormats[static_cast<int>(enc)][ci];
    out.encoding = enc;
    out.expand3 = tex.channels == 3;
    out.texelBytes = (tex.channels == 1 ? 1u : tex.channels == 2 ? 2u : 4u) *
                     static_cast<uint32_t>(MeshNode::encodingBytes(enc));
    if (enc != Enc::Float32) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(allocator_.device().physicalDevice(), format, &props);
        if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
            LOG_ERROR("SceneGpuResources: shader texture %s: this GPU does not filter its encoding",
                      tex.name.c_str());
            return false;
        }
    }
    const uint32_t mips = tex.mipmap ? mipCount(tex.w, tex.h, tex.volume ? tex.layers : 1) : 1;

    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    if (mips > 1) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!allocator_.createImage(width, height, format, usage,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out.image, mips, VK_SAMPLE_COUNT_1_BIT,
                                VK_IMAGE_ASPECT_COLOR_BIT, tex.volume ? 1u : layers, 0,
                                tex.layers > 0 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                tex.volume ? layers : 0u)) {
        return false;
    }

    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = tex.mipmap ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = tex.repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = (tex.repeat && !tex.clampT) ? VK_SAMPLER_ADDRESS_MODE_REPEAT
                                                    : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = tex.volume && tex.repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxLod = static_cast<float>(mips);
    out.image.sampler = allocator_.device().sampler(info);
    if (out.image.sampler == VK_NULL_HANDLE) {
        allocator_.destroyImage(out.image);
        return false;
    }
    return true;
}

void SceneGpuResources::beginRender() {
    ++render_;
    for (auto it = sharedImages_.begin(); it != sharedImages_.end();) {
        if (!it->second.owner.expired()) {
            ++it;
            continue;
        }
        allocator_.destroyImage(it->second.tex.image);
        it = sharedImages_.erase(it);
    }
    // (An undrawn slot's image is made again when it is drawn.)
    constexpr uint64_t kUndrawn = 600;
    for (auto it = bufferImages_.begin(); it != bufferImages_.end();) {
        if (!it->second.owner.expired() && render_ - it->second.copiedRender < kUndrawn) {
            ++it;
            continue;
        }
        allocator_.destroyImage(it->second.tex.image);
        it = bufferImages_.erase(it);
    }
}

const SceneVkImage* SceneGpuResources::bufferTexture(MeshNode::UserTexture& tex) {
    const BufferImageKey key{tex.source.get(), tex.w, tex.h, tex.layers, tex.channels, tex.volume,
                             tex.repeat, tex.mipmap, static_cast<int>(tex.encoding), tex.atlas};
    if (auto it = bufferImages_.find(key); it != bufferImages_.end()) {
        const BufferImage& held = it->second;
        if (held.copiedRender == render_ && held.tex.image.isValid() && held.owner.lock() == tex.source)
            return &held.tex.image;
    }
    if (aside::refuse()) return nullptr;
    BufferImage& entry = bufferImages_[key];
    // (An address freed and used again is another buffer's.)
    if (!entry.tex.image.isValid() || entry.owner.lock() != tex.source) {
        allocator_.destroyImage(entry.tex.image);
        entry = BufferImage{};
        if (!createUserTexture(tex, entry.tex)) {
            LOG_ERROR("SceneGpuResources: Failed allocating shader texture %s (%dx%d) of a buffer",
                      tex.name.c_str(), tex.w, tex.h);
            bufferImages_.erase(key);
            return nullptr;
        }
        entry.owner = tex.source;
    }
    SceneVkImage& image = entry.tex.image;
    if (entry.copiedRender == render_) return &image;
    entry.copiedRender = render_;
    // A buffer whose writer logs the parts it rewrites has those alone
    // copied once the image holds the rest; any other, all of it. Part
    // p (w x h, packed in the buffer one after another) is layer p, or
    // with an atlas cell p % atlas^2 of layer p / atlas^2.
    const render::ComputeBuffer& src = *tex.source;
    const uint32_t parts = tex.layers > 0 ? static_cast<uint32_t>(tex.layers) : 1;
    const uint32_t atlas = static_cast<uint32_t>(std::max(tex.atlas, 1));
    const bool logged = parts > 1 && !tex.volume && src.layerParts() == parts;
    const bool all = !logged || entry.copiedLog == 0;
    if (atlas == 1 && all) {
        allocator_.copyBufferToImage(image, src.buffer());
    } else if (all || src.layerCount() != entry.copiedLog) {
        const uint32_t w = static_cast<uint32_t>(tex.w), h = static_cast<uint32_t>(tex.h);
        const VkDeviceSize partBytes = VkDeviceSize{w} * h * entry.tex.texelBytes;
        const VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        std::vector<VkBufferImageCopy> regions;
        for (uint32_t p = 0; p < parts; ++p) {
            if (!all && src.layerStamp(p) <= entry.copiedLog) continue;
            // Neighbouring layers go in one region.
            if (atlas == 1 && !regions.empty()) {
                VkBufferImageCopy& last = regions.back();
                if (last.imageSubresource.baseArrayLayer + last.imageSubresource.layerCount == p) {
                    ++last.imageSubresource.layerCount;
                    continue;
                }
            }
            const uint32_t cell = p % (atlas * atlas);
            VkBufferImageCopy r{};
            r.bufferOffset = partBytes * p;
            r.imageSubresource = {aspect, 0, p / (atlas * atlas), 1};
            r.imageOffset = {static_cast<int32_t>((cell % atlas) * w), static_cast<int32_t>((cell / atlas) * h), 0};
            r.imageExtent = {w, h, 1};
            regions.push_back(r);
        }
        allocator_.copyBufferToImageRegions(image, src.buffer(), regions);
    }
    entry.copiedLog = logged ? std::max<uint64_t>(src.layerCount(), 1) : 0;
    return &image;
}

const SceneVkImage* SceneGpuResources::sharedTexture(MeshNode::UserTexture& tex) {
    // (An address freed and used again is another's texels.)
    if (auto it = sharedImages_.find(tex.texels.get()); it != sharedImages_.end()) {
        const SharedImage& held = it->second;
        if (held.tex.image.isValid() && held.owner.lock() == tex.texels) return &held.tex.image;
    }
    if (aside::refuse()) return nullptr;
    SharedImage& entry = sharedImages_[tex.texels.get()];
    allocator_.destroyImage(entry.tex.image);
    if (!createUserTexture(tex, entry.tex)) {
        LOG_ERROR("SceneGpuResources: Failed allocating shared shader texture %s (%dx%d)", tex.name.c_str(), tex.w, tex.h);
        sharedImages_.erase(tex.texels.get());
        return nullptr;
    }
    ImageRegion region;
    region.layerCount = tex.layers > 0 ? static_cast<uint32_t>(tex.layers) : 1;
    allocator_.uploadImage(entry.tex.image, tex.texels->bytes.data(), tex.texels->bytes.size(), region, tex.mipmap);
    noteTextureUpload(tex.texels->bytes.size());
    entry.owner = tex.texels;
    return &entry.tex.image;
}

const SceneVkImage* SceneGpuResources::userTexture(uint32_t id, MeshNode::UserTexture& tex) {
    if (tex.w <= 0 || tex.h <= 0) return nullptr;
    if (tex.texels || tex.source) {
        // (What the slot held of its own goes.)
        if (auto node = userTextures_.find(id); node != userTextures_.end()) {
            if (auto own = node->second.find(tex.name); own != node->second.end()) {
                if (aside::refuse()) return nullptr;
                allocator_.destroyImage(own->second.image);
                node->second.erase(own);
            }
        }
        return tex.source ? bufferTexture(tex) : sharedTexture(tex);
    }
    if (auto node = userTextures_.find(id); node != userTextures_.end()) {
        const auto own = node->second.find(tex.name);
        if (own != node->second.end() && own->second.generation == tex.generation && own->second.image.isValid() &&
            tex.subUpdates.empty() && tex.sliceUpdates.empty()) {
            return &own->second.image;
        }
    }
    if (aside::refuse()) return nullptr;
    UserTexture& entry = userTextures_[id][tex.name];

    // 3-channel data is widened to RGBA (no RGB32F sampling guarantee).
    auto widen = [&](const float* src, size_t texels, std::vector<float>& storage) -> const float* {
        if (!entry.expand3) return src;
        storage.resize(texels * 4);
        for (size_t p = 0; p < texels; ++p) {
            storage[p * 4 + 0] = src[p * 3 + 0];
            storage[p * 4 + 1] = src[p * 3 + 1];
            storage[p * 4 + 2] = src[p * 3 + 2];
            storage[p * 4 + 3] = 1.0f;
        }
        return storage.data();
    };
    std::vector<float> widened;
    std::vector<uint8_t> encoded;
    // The staged floats at the slot's encoding (texels of the image's channels).
    auto staged = [&](const float* src, size_t n) -> const void* {
        const float* w = widen(src, n, widened);
        const size_t per = entry.texelBytes / static_cast<uint32_t>(MeshNode::encodingBytes(entry.encoding));
        return encodeTexels(w, n * per, entry.encoding, encoded);
    };

    if (entry.generation != tex.generation || !entry.image.isValid()) {
        allocator_.destroyImage(entry.image);
        if (!createUserTexture(tex, entry)) {
            LOG_ERROR("SceneGpuResources: Failed allocating shader texture %s (%dx%d) of node %u",
                      tex.name.c_str(), tex.w, tex.h, id);
            userTextures_[id].erase(tex.name);
            return nullptr;
        }
        // The full image already carries every staged write.
        const uint32_t layers = tex.layers > 0 ? static_cast<uint32_t>(tex.layers) : 1;
        const size_t count = static_cast<size_t>(tex.w) * tex.h * layers;
        if (tex.data.size() >= count * static_cast<size_t>(tex.channels)) {
            ImageRegion region;
            region.layerCount = layers;
            allocator_.uploadImage(entry.image, staged(tex.data.data(), count), count * entry.texelBytes, region,
                                   tex.mipmap);
        }
        entry.generation = tex.generation;
        tex.subUpdates.clear();
        tex.sliceUpdates.clear();
        noteTextureUpload(count * entry.texelBytes);
    }
    for (const auto& sub : tex.subUpdates) {
        if (sub.w <= 0 || sub.h <= 0 || sub.data.empty()) continue;
        ImageRegion region;
        region.x = sub.x;
        region.y = sub.y;
        region.width = static_cast<uint32_t>(sub.w);
        region.height = static_cast<uint32_t>(sub.h);
        const size_t count = static_cast<size_t>(sub.w) * sub.h;
        allocator_.uploadImage(entry.image, staged(sub.data.data(), count), count * entry.texelBytes, region,
                               tex.mipmap);
    }
    tex.subUpdates.clear();
    for (const auto& slice : tex.sliceUpdates) {
        if (slice.layer < 0 || slice.layer >= tex.layers || slice.data.empty()) continue;
        ImageRegion region;
        region.layer = static_cast<uint32_t>(slice.layer);
        const size_t count = static_cast<size_t>(tex.w) * tex.h;
        // (A 3D slot's mips are of all its slices: made once, after the last.)
        allocator_.uploadImage(entry.image, staged(slice.data.data(), count), count * entry.texelBytes, region,
                               tex.mipmap && (!tex.volume || &slice == &tex.sliceUpdates.back()));
    }
    tex.sliceUpdates.clear();
    return &entry.image;
}

void SceneGpuResources::pruneUserTextures(uint32_t id, const std::vector<MeshNode::UserTexture>& live) {
    auto node = userTextures_.find(id);
    if (node == userTextures_.end()) return;
    for (auto it = node->second.begin(); it != node->second.end();) {
        const bool present = std::any_of(live.begin(), live.end(),
                                         [&](const MeshNode::UserTexture& t) { return t.name == it->first; });
        if (present) {
            ++it;
        } else if (aside::refuse()) {
            return;
        } else {
            allocator_.destroyImage(it->second.image);
            it = node->second.erase(it);
        }
    }
    if (node->second.empty()) userTextures_.erase(node);
}

const SceneVkImage* SceneGpuResources::shadeMap(const ShadeMapBinding& binding) {
    if (!binding.pixels || binding.width <= 0 || binding.height <= 0) return nullptr;
    Texture& map = shadeMaps_[binding.pixels];
    if (map.image.isValid() && map.generation == binding.generation &&
        map.image.width == static_cast<uint32_t>(binding.width) &&
        map.image.height == static_cast<uint32_t>(binding.height)) {
        return &map.image;
    }
    allocator_.destroyImage(map.image);
    TextureDesc desc{};
    desc.width = static_cast<uint32_t>(binding.width);
    desc.height = static_cast<uint32_t>(binding.height);
    desc.format = VK_FORMAT_R8_UNORM;
    desc.magFilter = VK_FILTER_NEAREST;
    desc.minFilter = VK_FILTER_NEAREST;
    desc.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    desc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    desc.generateMipmaps = false;
    if (!allocator_.createTexture2D(binding.pixels, desc, map.image)) {
        LOG_ERROR("SceneGpuResources: Failed uploading the %dx%d shade map", binding.width, binding.height);
        shadeMaps_.erase(binding.pixels);
        return nullptr;
    }
    map.generation = binding.generation;
    return &map.image;
}

void SceneGpuResources::retainShadeMaps(const std::vector<const uint8_t*>& live) {
    for (auto it = shadeMaps_.begin(); it != shadeMaps_.end();) {
        if (std::find(live.begin(), live.end(), it->first) != live.end()) {
            ++it;
        } else {
            allocator_.destroyImage(it->second.image);
            it = shadeMaps_.erase(it);
        }
    }
}

const GpuInstances* SceneGpuResources::instances(uint32_t id, uint64_t generation, const float* rows, size_t count,
                                                 size_t held) {
    const auto known = instances_.find(id);
    if (known == instances_.end() && aside::refuse()) return nullptr;
    GpuInstances& e = known != instances_.end() ? known->second : instances_[id];
    if (e.seen != generation) { e.seen = generation; e.stableRenders = 0; }
    if (e.generation == generation && e.count >= count && e.rows.buffer != VK_NULL_HANDLE) return &e;
    if (e.stableRenders + 1 < kInstancesStable || count == 0) {
        ++e.stableRenders;
        return nullptr;
    }
    if (aside::refuse()) return nullptr;
    count = std::max(count, held);
    allocator_.destroyBuffer(e.rows);
    e.generation = 0;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                     allocator_.device().context().rayQueryInputUsage();
    const VkDeviceSize rowBytes = count * 16 * sizeof(float);
    if (!allocator_.createBuffer(rowBytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, e.rows) ||
        !allocator_.stageAndUploadBuffer(e.rows.buffer, rows, rowBytes)) {
        allocator_.destroyBuffer(e.rows);
        return nullptr;
    }
    e.count = count;
    e.generation = generation;
    return &e;
}

const SceneVkBuffer* SceneGpuResources::autoInstanceSpheres(uint32_t id, uint64_t instanceGen, uint64_t boundsGen,
                                                            const bromath::AABB3& localBounds, const float* rows,
                                                            size_t count) {
    if (!rows || count == 0) return nullptr;
    if (auto it = autoSpheres_.find(id); it != autoSpheres_.end()) {
        const AutoSpheres& held = it->second;
        if (held.buffer.buffer != VK_NULL_HANDLE && held.instanceGen == instanceGen && held.boundsGen == boundsGen &&
            held.count >= count) {
            return &held.buffer;
        }
    }
    if (aside::refuse()) return nullptr;
    AutoSpheres& e = autoSpheres_[id];
    allocator_.destroyBuffer(e.buffer);
    e.count = 0;
    e.instanceGen = 0;
    e.boundsGen = 0;
    const bromath::Vec3 lc = (localBounds.min + localBounds.max) * 0.5f;
    const bromath::Vec3 lh = (localBounds.max - localBounds.min) * 0.5f;
    const float lr = std::sqrt(lh.x * lh.x + lh.y * lh.y + lh.z * lh.z);
    const VkDeviceSize bytes = count * 4 * sizeof(float);
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!allocator_.createBuffer(bytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, e.buffer) ||
        !allocator_.stageAndUploadBuffer(e.buffer.buffer, bytes, 0, [rows, count, lc, lr](uint8_t* dst) {
            auto* out = reinterpret_cast<float*>(dst);
            for (size_t i = 0; i < count; ++i) {
                const float* o = rows + i * 16;
                out[i * 4 + 0] = o[0] * lc.x + o[1] * lc.y + o[2] * lc.z + o[3];
                out[i * 4 + 1] = o[4] * lc.x + o[5] * lc.y + o[6] * lc.z + o[7];
                out[i * 4 + 2] = o[8] * lc.x + o[9] * lc.y + o[10] * lc.z + o[11];
                const float sx = std::sqrt(o[0] * o[0] + o[4] * o[4] + o[8] * o[8]);
                const float sy = std::sqrt(o[1] * o[1] + o[5] * o[5] + o[9] * o[9]);
                const float sz = std::sqrt(o[2] * o[2] + o[6] * o[6] + o[10] * o[10]);
                out[i * 4 + 3] = lr * std::max({sx, sy, sz});
            }
        })) {
        allocator_.destroyBuffer(e.buffer);
        return nullptr;
    }
    e.count = count;
    e.instanceGen = instanceGen;
    e.boundsGen = boundsGen;
    return &e.buffer;
}

void SceneGpuResources::releaseNodes(std::span<const uint32_t> ids) {
    // (Shared geometry the nodes were the last to hold goes with them.)
    pruneShared();
    for (uint32_t id : ids) {
        if (auto it = instances_.find(id); it != instances_.end()) {
            allocator_.destroyBuffer(it->second.rows);
            instances_.erase(it);
        }
        if (auto it = autoSpheres_.find(id); it != autoSpheres_.end()) {
            allocator_.destroyBuffer(it->second.buffer);
            autoSpheres_.erase(it);
        }
        eraseNode(meshes_, id, [&](GpuMesh& m) { destroy(m); });
        eraseNode(textures_, id, [&](Texture& t) { allocator_.destroyImage(t.image); });
        if (auto it = skins_.find(id); it != skins_.end()) {
            allocator_.destroyBuffer(it->second.buffer);
            skins_.erase(it);
        }
        if (auto it = userTextures_.find(id); it != userTextures_.end()) {
            for (auto& [name, t] : it->second) allocator_.destroyImage(t.image);
            userTextures_.erase(it);
        }
    }
}

void SceneGpuResources::cleanup() {
    for (auto& [k, m] : meshes_) destroy(m);
    meshes_.clear();
    for (auto& [g, s] : shared_) {
        destroy(s.mesh);
        allocator_.destroyBuffer(s.skin);
    }
    shared_.clear();
    for (auto& [k, t] : textures_) allocator_.destroyImage(t.image);
    textures_.clear();
    for (auto& [k, s] : skins_) allocator_.destroyBuffer(s.buffer);
    skins_.clear();
    for (auto& [k, g] : instances_) allocator_.destroyBuffer(g.rows);
    instances_.clear();
    for (auto& [k, s] : autoSpheres_) allocator_.destroyBuffer(s.buffer);
    autoSpheres_.clear();
    for (auto& [id, slots] : userTextures_) {
        for (auto& [name, t] : slots) allocator_.destroyImage(t.image);
    }
    userTextures_.clear();
    for (auto& [texels, s] : sharedImages_) allocator_.destroyImage(s.tex.image);
    sharedImages_.clear();
    for (auto& [key, b] : bufferImages_) allocator_.destroyImage(b.tex.image);
    bufferImages_.clear();
    for (auto& [pixels, t] : shadeMaps_) allocator_.destroyImage(t.image);
    shadeMaps_.clear();
}

}  // namespace bro::scene::vk
