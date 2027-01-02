// SceneMeshDrawer::customSet: a custom-shader mesh's set 4 (its uniform
// block, textures and storage buffers), shared within a frame by meshes
// whose sets would hold the same.
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/draw/scene_vk_custom_shader.h"
#include "scene/vulkan/frame/scene_aside.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "util/log.h"
#include <brokernel/lowering.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace bro::scene::vk {

namespace {

void append(std::vector<uint8_t>& key, const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    key.insert(key.end(), b, b + n);
}

// A word at a time (the key is mostly 4- and 8-byte fields); equal keys are
// confirmed by their bytes, so this need only spread them.
uint64_t keyHash(const std::vector<uint8_t>& key) {
    uint64_t h = 1469598103934665603ull ^ key.size();
    size_t i = 0;
    for (; i + 8 <= key.size(); i += 8) {
        uint64_t w;
        std::memcpy(&w, key.data() + i, 8);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    for (; i < key.size(); ++i) h = (h ^ key[i]) * 1099511628211ull;
    return h;
}

} // namespace

VkDescriptorSet SceneMeshDrawer::customSet(SceneFrame& frame, uint32_t nodeId, const CustomShaderState& cs,
                                           const CustomProgram& prog,
                                           std::vector<MeshNode::UserTexture>* textures,
                                           const std::vector<CustomShaderBuffer>& buffers) {
    // (The block and key are this thread's, kept: a set a mesh a frame
    // allocates nothing once they have grown.)
    thread_local std::vector<uint8_t> ubo;
    ubo.assign(prog.iface.uboSize(), 0);
    // (Which value each field takes is found by name once, and kept with the
    // hook: uniforms are only ever added to it.)
    const size_t given = cs.uniforms.size();
    const auto& fields = prog.iface.uniforms();
    if (cs.placesOf != prog.serial || cs.placesGiven != given) {
        if (aside::refuse()) return VK_NULL_HANDLE;
        cs.places.assign(fields.size(), -1);
        for (size_t f = 0; f < fields.size(); ++f) {
            for (size_t k = 0; k < given && cs.places[f] < 0; ++k)
                if (cs.uniforms[k].name == fields[f].name) cs.places[f] = static_cast<int32_t>(k);
        }
        cs.placesOf = prog.serial;
        cs.placesGiven = given;
    }
    for (size_t f = 0; f < fields.size(); ++f) {
        if (cs.places[f] < 0) continue;
        const CustomShaderInterface::Uniform& slot = fields[f];
        const auto& u = cs.uniforms[static_cast<size_t>(cs.places[f])];
        if (!u.matched) {
            if (aside::refuse()) return VK_NULL_HANDLE;
            u.matched = true;
        }
        // The field's own components: a value's past them are not its.
        const int comps = std::clamp(std::min(u.comps, static_cast<int>(slot.lanes)), 1, 4);
        if (slot.offset + comps * 4 > ubo.size()) continue;
        for (int c = 0; c < comps; ++c) {
            if (slot.integer) {
                const int32_t v = static_cast<int32_t>(std::lround(u.v[c]));
                std::memcpy(ubo.data() + slot.offset + c * 4, &v, 4);
            } else {
                std::memcpy(ubo.data() + slot.offset + c * 4, &u.v[c], 4);
            }
        }
    }
    // A uniform no program has a field for, whose name the hook's sources do
    // not mention at all, is most likely a misspelling: said once.
    for (const auto& u : cs.uniforms) {
        if (u.matched || u.warned) continue;
        if (aside::refuse()) return VK_NULL_HANDLE;
        if (cs.mentions(u.name)) {
            u.matched = true;   // (read by a stage of its own; not looked for again)
            continue;
        }
        u.warned = true;
        std::string fields;
        for (const CustomShaderInterface::Uniform& slot : prog.iface.uniforms()) {
            fields += (fields.empty() ? "" : ", ") + slot.name;
        }
        LOG_WARN("setShaderUniform('%s'): the hook %s has no uniform field of that name (fields: %s)",
                 u.name.c_str(), cs.moduleFile.c_str(), fields.empty() ? "none" : fields.c_str());
    }
    SceneGpuResources& res = frame.gpu.resources;
    VkImageView views[CustomShaderInterface::kMaxSamplers];
    const auto& samplers = prog.iface.samplers();
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxSamplers; ++i) {
        const bool array = i < samplers.size() && samplers[i].array;
        const bool volume = i < samplers.size() && samplers[i].volume;
        views[i] = volume ? defaults_->zeroVolume.view : array ? defaults_->zeroArray.view : defaults_->white.view;
        if (!textures || i >= samplers.size()) continue;
        for (auto& t : *textures) {
            if (t.name != samplers[i].name || (t.layers > 0 && !t.volume) != array || t.volume != volume) continue;
            if (const SceneVkImage* img = res.userTexture(nodeId, t)) views[i] = img->view;
            break;
        }
    }
    if (textures) res.pruneUserTextures(nodeId, *textures);
    // A brokernel hook's storage buffers, by name; an unbound one is a byte
    // of the zero buffer, so its len() is 0.
    zeroBufferAddress(frame);
    const VkBuffer zero = zeroBuffer_ ? zeroBuffer_->buffer() : VK_NULL_HANDLE;
    VkBuffer bound[CustomShaderInterface::kMaxBuffers];
    VkDeviceSize boundSize[CustomShaderInterface::kMaxBuffers];
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxBuffers; ++i) {
        bound[i] = zero;
        boundSize[i] = 1;
        for (const CustomShaderInterface::KernelBuffer& slot : prog.iface.kernelBuffers()) {
            if (slot.binding != CustomShaderInterface::kBuffersBinding + i) continue;
            for (const CustomShaderBuffer& b : buffers) {
                if (b.name != slot.name || !b.buffer || !b.buffer->buffer()) continue;
                bound[i] = b.buffer->buffer();
                boundSize[i] = b.buffer->size();
                break;
            }
            // `x_then`, left unbound: what `x` held at the last render, for
            // temporal antialiasing to follow what a kernel moves by it
            // (mesh.bk's Vertex::before). Empty where there is no such render.
            constexpr std::string_view kThen = "_then";
            const std::string_view name = slot.name;
            if (bound[i] != zero || !frame.temporal || !name.ends_with(kThen)) continue;
            const std::string_view base = name.substr(0, name.size() - kThen.size());
            for (const CustomShaderBuffer& b : buffers) {
                if (b.name != base || !b.buffer || !b.buffer->buffer()) continue;
                if (const VkBuffer then = motion_.noteHookBuffer(frame, b.buffer->buffer(), b.buffer->size())) {
                    bound[i] = then;
                    boundSize[i] = b.buffer->size();
                }
                break;
            }
        }
    }

    // Meshes whose sets would hold the same (one hook, its uniforms, its
    // textures and buffers) share this frame's one. Not while probing or
    // profiling, whose records are each node's.
    const bool share = !probeActive_ && !profileActive_;
    thread_local std::vector<uint8_t> key;
    SharedSets& shared = shared_[render::VulkanFrames::lane()];
    uint64_t hash = 0;
    if (share) {
        const uint64_t serial = frame.gpu.device.frames().frameSerial();
        if (serial != shared.serial) {
            shared.serial = serial;
            shared.sets.clear();
            shared.keys.clear();
            shared.byHash.clear();
        }
        key.clear();
        const CustomProgram* p = &prog;
        append(key, &p, sizeof(p));
        append(key, ubo.data(), ubo.size());
        append(key, views, sizeof(views));
        append(key, bound, sizeof(bound));
        append(key, boundSize, sizeof(boundSize));
        hash = keyHash(key);
        if (auto it = shared.byHash.find(hash); it != shared.byHash.end()) {
            const SharedSet& s = shared.sets[it->second];
            if (s.len == key.size() && std::memcmp(shared.keys.data() + s.off, key.data(), key.size()) == 0)
                return s.set;
            hash = 0;   // a collision: this one goes unshared
        }
    }

    const VkDescriptorBufferInfo uboInfo = frame.gpu.device.frameUniform(ubo.data(), ubo.size());
    VkDescriptorSet set = frame.gpu.device.frameSet(defaults_->customLayout);
    if (uboInfo.buffer == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(0, uboInfo.buffer, uboInfo.range, uboInfo.offset);
    constexpr VkDescriptorType kImage = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxSamplers; ++i)
        writer.writeImage(i + 1, views[i], VK_NULL_HANDLE, kRead, kImage);
    static_assert(CustomShaderInterface::kMaxSamplers == SceneDefaults::kCustomImages);
    constexpr VkDescriptorType kStorage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxBuffers; ++i) {
        if (bound[i])
            writer.writeBuffer(CustomShaderInterface::kBuffersBinding + i, bound[i], boundSize[i], 0, kStorage);
    }
    if (probeActive_ && !prog.probes.empty()) {
        const VkDeviceSize probeBytes = ((4 + prog.probes.size() * 5) * sizeof(float) + 15) & ~VkDeviceSize(15);
        const VkDeviceSize align =
            frame.gpu.device.context().deviceProperties().limits.minStorageBufferOffsetAlignment;
        render::UploadSlice slice = frame.gpu.device.frameUpload(probeBytes, std::max<VkDeviceSize>(align, 16));
        if (slice) {
            std::memset(slice.mapped, 0, probeBytes);
            const int32_t tx = prog.isVolume ? (probeX_ / 2) : probeX_;
            const int32_t ty = prog.isVolume ? (probeY_ / 2) : probeY_;
            std::memcpy(static_cast<uint8_t*>(slice.mapped) + 0, &tx, 4);
            std::memcpy(static_cast<uint8_t*>(slice.mapped) + 4, &ty, 4);
            writer.writeBuffer(23, slice.buffer, probeBytes, slice.offset, kStorage);
            probeRecords_.push_back({nodeId, static_cast<const float*>(slice.mapped), prog.probes});
        }
    }
    if (profileActive_ && !prog.isVolume && !prog.fsProfile[2].empty()) {
        // The stage's slots (kMaxProfileSlots of kProfileSlotWords u32 words),
        // zeroed; its subgroups add to them.
        const VkDeviceSize bytes = brokernel::kMaxProfileSlots * brokernel::kProfileSlotWords * sizeof(uint32_t);
        const VkDeviceSize align =
            frame.gpu.device.context().deviceProperties().limits.minStorageBufferOffsetAlignment;
        render::UploadSlice slice = frame.gpu.device.frameUpload(bytes, std::max<VkDeviceSize>(align, 16));
        if (slice) {
            std::memset(slice.mapped, 0, bytes);
            writer.writeBuffer(23, slice.buffer, bytes, slice.offset, kStorage);
            profileBySet_[set] = profileRecords_.size();
            profileRecords_.push_back({nodeId, static_cast<const uint32_t*>(slice.mapped), nullptr});
        }
    }
    writer.updateSet(device_, set);
    if (share && hash) {
        shared.byHash.emplace(hash, static_cast<uint32_t>(shared.sets.size()));
        shared.sets.push_back({static_cast<uint32_t>(shared.keys.size()), static_cast<uint32_t>(key.size()), set});
        shared.keys.insert(shared.keys.end(), key.begin(), key.end());
    }
    return set;
}

} // namespace bro::scene::vk
