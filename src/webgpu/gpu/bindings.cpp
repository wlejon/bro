#include "webgpu/gpu/bindings.h"

#include "render/vulkan_context.h"
#include "render/vulkan_descriptor_check.h"
#include "webgpu/gpu/external_texture.h"
#include "webgpu/spirv/spirv_generate.h"

#include <algorithm>
#include <array>

namespace bro::webgpu {

namespace {

constexpr uint32_t kSetsPerPool = 32;

bool isExternal(const BindGroupLayoutEntry& e) { return std::holds_alternative<ExternalTextureBindingLayout>(e.layout); }

/// Of an external texture's entry, its first plane's.
VkDescriptorType descriptorType(const BindGroupLayoutEntry& e) {
    if (const auto* b = std::get_if<BufferBindingLayout>(&e.layout)) {
        if (b->type == BufferBindingType::Uniform)
            return b->hasDynamicOffset ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        return b->hasDynamicOffset ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    if (std::holds_alternative<SamplerBindingLayout>(e.layout)) return VK_DESCRIPTOR_TYPE_SAMPLER;
    if (std::holds_alternative<TextureBindingLayout>(e.layout) || isExternal(e)) return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
}

VkShaderStageFlags vkStages(uint32_t visibility) {
    VkShaderStageFlags stages = 0;
    if (visibility & ShaderStage::Vertex) stages |= VK_SHADER_STAGE_VERTEX_BIT;
    if (visibility & ShaderStage::Fragment) stages |= VK_SHADER_STAGE_FRAGMENT_BIT;
    if (visibility & ShaderStage::Compute) stages |= VK_SHADER_STAGE_COMPUTE_BIT;
    return stages;
}

uint16_t accessCap(StorageTextureAccess access) {
    return access == StorageTextureAccess::WriteOnly  ? FormatCap::StorageWrite
           : access == StorageTextureAccess::ReadOnly ? FormatCap::StorageRead
                                                      : FormatCap::StorageReadWrite;
}

std::string checkEntry(const GPUDevice& device, const BindGroupLayoutEntry& e) {
    if (e.binding >= device.limits().maxBindingsPerBindGroup) return "its number is not below maxBindingsPerBindGroup";
    if (e.visibility & ~ShaderStage::All) return "its visibility is not a combination of GPUShaderStage";
    const bool inVertex = (e.visibility & ShaderStage::Vertex) != 0;
    if (std::holds_alternative<std::monostate>(e.layout)) return "it does not say what it is, once";
    if (const auto* b = std::get_if<BufferBindingLayout>(&e.layout)) {
        if (inVertex && b->type == BufferBindingType::Storage) return "a vertex shader cannot write a storage buffer";
    } else if (const auto* t = std::get_if<TextureBindingLayout>(&e.layout)) {
        if (t->multisampled && t->viewDimension != TextureViewDimension::D2) return "a multisampled texture is 2d";
        if (t->multisampled && t->sampleType == TextureSampleType::Float)
            return "a multisampled texture is not filterable (\"float\")";
    } else if (const auto* s = std::get_if<StorageTextureBindingLayout>(&e.layout)) {
        if (s->viewDimension == TextureViewDimension::Cube || s->viewDimension == TextureViewDimension::CubeArray)
            return "a storage texture is not a cube";
        if (!(formatCaps(s->format, device.features()) & accessCap(s->access)))
            return std::string(nameOf(s->format)) + " has no " + std::string(nameOf(s->access)) + " storage access";
        if (inVertex && s->access != StorageTextureAccess::ReadOnly)
            return "a vertex shader cannot write a storage texture";
    } else if (isExternal(e) && e.binding > spirv::kMaxExternalBinding) {
        return "an external texture's number is at most " + std::to_string(spirv::kMaxExternalBinding);
    }
    return {};
}

} // namespace

// -------------------------------------------------------------- DescriptorSets

DescriptorSets::DescriptorSets(VkDevice device, VkDescriptorSetLayout layout, std::vector<VkDescriptorPoolSize> perSet)
    : device_(device), layout_(layout), perSet_(std::move(perSet)) {
    // (A pool needs a size, a layout without bindings has none.)
    if (perSet_.empty()) perSet_.push_back({VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1});
}

DescriptorSets::~DescriptorSets() {
    for (VkDescriptorPool pool : pools_) vkDestroyDescriptorPool(device_, pool, nullptr);
    if (layout_ != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, layout_, nullptr);
}

VkDescriptorSet DescriptorSets::take() {
    if (free_.empty()) {
        std::vector<VkDescriptorPoolSize> sizes = perSet_;
        for (VkDescriptorPoolSize& s : sizes) s.descriptorCount *= kSetsPerPool;
        VkDescriptorPoolCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        info.maxSets = kSetsPerPool;
        info.poolSizeCount = static_cast<uint32_t>(sizes.size());
        info.pPoolSizes = sizes.data();
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(device_, &info, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
        pools_.push_back(pool);
        const std::vector<VkDescriptorSetLayout> layouts(kSetsPerPool, layout_);
        std::vector<VkDescriptorSet> sets(kSetsPerPool, VK_NULL_HANDLE);
        VkDescriptorSetAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc.descriptorPool = pool;
        alloc.descriptorSetCount = kSetsPerPool;
        alloc.pSetLayouts = layouts.data();
        if (vkAllocateDescriptorSets(device_, &alloc, sets.data()) != VK_SUCCESS) return VK_NULL_HANDLE;
        free_ = std::move(sets);
    }
    const VkDescriptorSet set = free_.back();
    free_.pop_back();
    return set;
}

// ---------------------------------------------------------- GPUBindGroupLayout

GPUBindGroupLayout::GPUBindGroupLayout(std::shared_ptr<GPUDevice> dev, const BindGroupLayoutDescriptor& d,
                                       uint64_t pipelineId)
    : GPUObject(std::move(dev), "BindGroupLayout", d.label), entries_(d.entries), pipelineId_(pipelineId) {
    std::sort(entries_.begin(), entries_.end(),
              [](const BindGroupLayoutEntry& a, const BindGroupLayoutEntry& b) { return a.binding < b.binding; });
    if (device().lost()) return;
    BindingCounts counts;
    std::string why;
    for (size_t i = 0; i < entries_.size() && why.empty(); ++i) {
        const BindGroupLayoutEntry& e = entries_[i];
        why = checkEntry(device(), e);
        if (why.empty() && i > 0 && entries_[i - 1].binding == e.binding) why = "it is there twice";
        if (why.empty() && isExternal(e)) {
            const spirv::ExternalBindings more = spirv::externalBindings(e.binding);
            if (entry(more.plane1) || entry(more.params))
                why = "an external texture there takes the numbers " + std::to_string(more.plane1) + " and " +
                      std::to_string(more.params) + " too";
        }
        if (!why.empty()) why = "binding " + std::to_string(e.binding) + ": " + why;
        counts.add(e);
    }
    if (why.empty()) why = counts.overLimit(device().limits());
    if (!why.empty()) {
        device().validationError("createBindGroupLayout: " + describe() + ": " + why);
        return;
    }

    std::vector<VkDescriptorSetLayoutBinding> bindings;
    std::vector<VkDescriptorPoolSize> sizes;
    const auto add = [&](uint32_t binding, VkDescriptorType type, uint32_t visibility) {
        bindings.push_back({binding, type, 1, vkStages(visibility), nullptr});
        auto it = std::find_if(sizes.begin(), sizes.end(), [&](const VkDescriptorPoolSize& s) { return s.type == type; });
        if (it == sizes.end()) sizes.push_back({type, 1});
        else ++it->descriptorCount;
    };
    for (const BindGroupLayoutEntry& e : entries_) {
        add(e.binding, descriptorType(e), e.visibility);
        if (const auto* b = std::get_if<BufferBindingLayout>(&e.layout); b && b->hasDynamicOffset) ++dynamicOffsets_;
        if (isExternal(e)) {
            const spirv::ExternalBindings more = spirv::externalBindings(e.binding);
            add(more.plane1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, e.visibility);
            add(more.params, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, e.visibility);
        }
    }
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = static_cast<uint32_t>(bindings.size());
    info.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(device().vk(), &info, nullptr, &layout_) != VK_SUCCESS) {
        layout_ = VK_NULL_HANDLE;
        device().error(ErrorFilter::OutOfMemory, "createBindGroupLayout: the device could not make " + describe());
        return;
    }
    sets_ = std::make_shared<DescriptorSets>(device().vk(), layout_, std::move(sizes));
    setValid(true);
}

GPUBindGroupLayout::GPUBindGroupLayout(std::shared_ptr<GPUDevice> dev, Invalid)
    : GPUObject(std::move(dev), "BindGroupLayout", {}) {}

GPUBindGroupLayout::~GPUBindGroupLayout() { releaseNative(); }

void GPUBindGroupLayout::releaseNative() {
    if (sets_) device().defer([sets = sets_] {});
    sets_.reset();
    layout_ = VK_NULL_HANDLE;
}

const BindGroupLayoutEntry* GPUBindGroupLayout::entry(uint32_t binding) const {
    for (const BindGroupLayoutEntry& e : entries_)
        if (e.binding == binding) return &e;
    return nullptr;
}

bool GPUBindGroupLayout::equivalent(const GPUBindGroupLayout& other) const {
    return this == &other || (pipelineId_ == other.pipelineId_ && entries_ == other.entries_);
}

// --------------------------------------------------------------- BindingCounts

void BindingCounts::add(const BindGroupLayoutEntry& e) {
    const auto* buffer = std::get_if<BufferBindingLayout>(&e.layout);
    if (buffer && buffer->hasDynamicOffset)
        ++(buffer->type == BufferBindingType::Uniform ? dynamicUniforms_ : dynamicStorages_);
    for (uint32_t i = 0; i < 3; ++i) {
        if (!(e.visibility & (1u << i))) continue;
        Stage& s = stages_[i];
        if (buffer) ++(buffer->type == BufferBindingType::Uniform ? s.uniforms : s.storages);
        else if (std::holds_alternative<SamplerBindingLayout>(e.layout)) ++s.samplers;
        else if (std::holds_alternative<TextureBindingLayout>(e.layout)) ++s.textures;
        else if (std::holds_alternative<StorageTextureBindingLayout>(e.layout)) ++s.storageTextures;
        else if (isExternal(e)) {
            // (What the standard counts one as, whatever it takes here.)
            s.textures += 4;
            ++s.samplers;
            ++s.uniforms;
        }
    }
}

std::string BindingCounts::overLimit(const Limits& l) const {
    const auto over = [](uint64_t count, uint64_t limit, const char* name) {
        return count > limit ? std::to_string(count) + " is more than " + name + " (" + std::to_string(limit) + ")"
                             : std::string();
    };
    std::string why = over(dynamicUniforms_, l.maxDynamicUniformBuffersPerPipelineLayout,
                           "maxDynamicUniformBuffersPerPipelineLayout");
    if (why.empty())
        why = over(dynamicStorages_, l.maxDynamicStorageBuffersPerPipelineLayout,
                   "maxDynamicStorageBuffersPerPipelineLayout");
    for (const Stage& s : stages_) {
        if (why.empty()) why = over(s.uniforms, l.maxUniformBuffersPerShaderStage, "maxUniformBuffersPerShaderStage");
        if (why.empty()) why = over(s.storages, l.maxStorageBuffersPerShaderStage, "maxStorageBuffersPerShaderStage");
        if (why.empty()) why = over(s.textures, l.maxSampledTexturesPerShaderStage, "maxSampledTexturesPerShaderStage");
        if (why.empty()) why = over(s.samplers, l.maxSamplersPerShaderStage, "maxSamplersPerShaderStage");
        if (why.empty())
            why = over(s.storageTextures, l.maxStorageTexturesPerShaderStage, "maxStorageTexturesPerShaderStage");
    }
    return why;
}

// ----------------------------------------------------------- GPUPipelineLayout

GPUPipelineLayout::GPUPipelineLayout(std::shared_ptr<GPUDevice> dev, const PipelineLayoutDescriptor& d)
    : GPUObject(std::move(dev), "PipelineLayout", d.label), groups_(d.bindGroupLayouts) {
    if (device().lost()) return;
    std::string why;
    if (groups_.size() > device().limits().maxBindGroups) why = "more groups than maxBindGroups";
    BindingCounts counts;
    std::vector<VkDescriptorSetLayout> sets;
    for (const auto& group : groups_) {
        if (!why.empty()) break;
        if (!group) {
            sets.push_back(device().emptySetLayout());
            continue;
        }
        if (!device().usable(group.get(), "a bind group layout", why)) break;
        for (const BindGroupLayoutEntry& e : group->entries()) counts.add(e);
        sets.push_back(group->vk());
    }
    if (why.empty()) why = counts.overLimit(device().limits());
    if (!why.empty()) {
        device().validationError("createPipelineLayout: " + describe() + ": " + why);
        return;
    }
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = static_cast<uint32_t>(sets.size());
    info.pSetLayouts = sets.data();
    if (vkCreatePipelineLayout(device().vk(), &info, nullptr, &layout_) != VK_SUCCESS) {
        layout_ = VK_NULL_HANDLE;
        device().error(ErrorFilter::OutOfMemory, "createPipelineLayout: the device could not make " + describe());
        return;
    }
    setValid(true);
}

GPUPipelineLayout::~GPUPipelineLayout() { releaseNative(); }

void GPUPipelineLayout::releaseNative() {
    if (layout_ == VK_NULL_HANDLE) return;
    const VkDevice vk = device().vk();
    device().defer([vk, layout = layout_] { vkDestroyPipelineLayout(vk, layout, nullptr); });
    layout_ = VK_NULL_HANDLE;
}

// ---------------------------------------------------------------- GPUBindGroup

GPUBindGroup::GPUBindGroup(std::shared_ptr<GPUDevice> dev, const BindGroupDescriptor& d)
    : GPUObject(std::move(dev), "BindGroup", d.label), layout_(d.layout) {
    if (device().lost()) return;
    if (std::string why = bind(d); !why.empty()) {
        device().validationError("createBindGroup: " + describe() + ": " + why);
        return;
    }
    setValid(true);
    write();
}

GPUBindGroup::~GPUBindGroup() { releaseNative(); }

void GPUBindGroup::releaseNative() {
    if (set_ != VK_NULL_HANDLE) device().defer([sets = sets_, set = set_] { sets->giveBack(set); });
    set_ = VK_NULL_HANDLE;
    sets_.reset();
}

uint64_t GPUBindGroup::boundSize(uint32_t binding) const {
    for (const auto& [b, size] : sizes_)
        if (b == binding) return size;
    return 0;
}

std::string GPUBindGroup::bind(const BindGroupDescriptor& d) {
    std::string why;
    if (!device().usable(layout_.get(), "the layout", why)) return why;
    const Limits& limits = device().limits();
    if (d.entries.size() != layout_->entries().size())
        return std::to_string(d.entries.size()) + " entries for a layout of " +
               std::to_string(layout_->entries().size());
    entries_ = d.entries;
    std::sort(entries_.begin(), entries_.end(),
              [](const BindGroupEntry& a, const BindGroupEntry& b) { return a.binding < b.binding; });

    for (size_t i = 0; i < entries_.size(); ++i) {
        BindGroupEntry& e = entries_[i];
        const BindGroupLayoutEntry& l = layout_->entries()[i];
        const std::string at = "binding " + std::to_string(e.binding) + ": ";
        if (e.binding != l.binding) return at + "the layout has none, or it is there twice";
        const VkPipelineStageFlags2 stages = shaderPipelineStages(l.visibility);

        if (const auto* bl = std::get_if<BufferBindingLayout>(&l.layout)) {
            auto* b = std::get_if<BufferBinding>(&e.resource);
            if (!b) return at + "the layout wants a buffer";
            if (!device().usable(b->buffer.get(), "the buffer", why)) return at + why;
            const bool uniform = bl->type == BufferBindingType::Uniform;
            if (!(b->buffer->usage() & (uniform ? BufferUsage::Uniform : BufferUsage::Storage)))
                return at + b->buffer->describe() + " was made without " + (uniform ? "UNIFORM" : "STORAGE");
            const uint64_t alignment =
                uniform ? limits.minUniformBufferOffsetAlignment : limits.minStorageBufferOffsetAlignment;
            if (b->offset % alignment != 0)
                return at + "the offset is not a multiple of " + std::to_string(alignment);
            if (b->offset > b->buffer->size()) return at + "the offset is past the buffer's end";
            const uint64_t size = b->size.value_or(b->buffer->size() - b->offset);
            if (size == 0) return at + "it binds no bytes";
            if (size > b->buffer->size() - b->offset) return at + "it runs past the buffer's end";
            if (size > (uniform ? limits.maxUniformBufferBindingSize : limits.maxStorageBufferBindingSize))
                return at + std::to_string(size) + " bytes are more than " +
                       (uniform ? "maxUniformBufferBindingSize" : "maxStorageBufferBindingSize");
            if (size < bl->minBindingSize)
                return at + std::to_string(size) + " bytes are less than the layout's minBindingSize";
            if (!uniform && size % 4 != 0) return at + "a storage buffer's size is a multiple of 4";
            b->size = size;
            sizes_.emplace_back(e.binding, size);
            if (bl->hasDynamicOffset) dynamic_.push_back({e.binding, b->offset, size, b->buffer->size(), !uniform});
            if (stages != 0) {
                const bool writes = bl->type == BufferBindingType::Storage;
                const VkAccessFlags2 access =
                    uniform  ? VK_ACCESS_2_UNIFORM_READ_BIT
                    : writes ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT
                             : VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
                buffers_.push_back({b->buffer, uniform ? Use::Constant : writes ? Use::Storage : Use::StorageRead,
                                    stages, access, b->offset, size,
                                    bl->hasDynamicOffset ? static_cast<int32_t>(dynamic_.size()) - 1 : -1});
            }
        } else if (const auto* sl = std::get_if<SamplerBindingLayout>(&l.layout)) {
            auto* s = std::get_if<std::shared_ptr<GPUSampler>>(&e.resource);
            if (!s) return at + "the layout wants a sampler";
            if (!device().usable(s->get(), "the sampler", why)) return at + why;
            if ((*s)->comparison() != (sl->type == SamplerBindingType::Comparison) ||
                ((*s)->filtering() && sl->type == SamplerBindingType::NonFiltering))
                return at + (*s)->describe() + " is not " + std::string(nameOf(sl->type));
        } else if (isExternal(l)) {
            if (auto* view = std::get_if<std::shared_ptr<GPUTextureView>>(&e.resource)) {
                if (!device().usable(view->get(), "the texture view", why)) return at + why;
                const GPUTextureView& v = **view;
                if (!(v.usage() & TextureUsage::TextureBinding) || v.dimension() != TextureViewDimension::D2 ||
                    v.range().mips != 1 || v.texture().sampleCount() != 1 ||
                    (v.format() != TextureFormat::RGBA8Unorm && v.format() != TextureFormat::BGRA8Unorm &&
                     v.format() != TextureFormat::RGBA16Float))
                    return at + "a view bound as an external texture is a 2d TEXTURE_BINDING of one level and "
                                "sample, rgba8unorm, bgra8unorm or rgba16float";
                e.resource = std::make_shared<GPUExternalTexture>(device().shared_from_this(), *view);
            }
            auto* x = std::get_if<std::shared_ptr<GPUExternalTexture>>(&e.resource);
            if (!x) return at + "the layout wants an external texture";
            if (!device().usable(x->get(), "the external texture", why)) return at + why;
            if ((*x)->expired()) return at + (*x)->describe() + " has expired";
            if (stages != 0) {
                for (int plane = 0; plane < 2; ++plane)
                    if (plane == 0 || (*x)->plane(1) != (*x)->plane(0))
                        textures_.push_back({(*x)->plane(plane), Use::Constant, stages,
                                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                             (*x)->plane(plane)->texture().sampledLayout()});
                buffers_.push_back({(*x)->params(), Use::Constant, stages, VK_ACCESS_2_UNIFORM_READ_BIT, 0,
                                    (*x)->params()->size(), -1});
            }
        } else {
            auto* view = std::get_if<std::shared_ptr<GPUTextureView>>(&e.resource);
            if (!view) return at + "the layout wants a texture view";
            if (!device().usable(view->get(), "the texture view", why)) return at + why;
            GPUTextureView& v = **view;
            GPUTexture& texture = v.texture();
            if (const auto* tl = std::get_if<TextureBindingLayout>(&l.layout)) {
                if (!(v.usage() & TextureUsage::TextureBinding))
                    return at + texture.describe() + " is not a TEXTURE_BINDING";
                if (v.dimension() != tl->viewDimension)
                    return at + "the view is " + std::string(nameOf(v.dimension())) + ", the layout " +
                           std::string(nameOf(tl->viewDimension));
                if ((texture.sampleCount() > 1) != tl->multisampled)
                    return at + "the texture and the layout do not agree on being multisampled";
                const uint8_t aspects = selectAspects(texture.format(), v.aspect());
                if (aspects == (FormatAspect::Depth | FormatAspect::Stencil))
                    return at + "a view that is bound has one aspect, depth or stencil";
                const uint8_t wanted = static_cast<uint8_t>(1u << static_cast<uint32_t>(tl->sampleType));
                if (!(formatSampleTypes(v.format(), device().features()) & wanted))
                    return at + std::string(nameOf(v.format())) + " is not " + std::string(nameOf(tl->sampleType));
                if (stages != 0)
                    textures_.push_back({*view, Use::Constant, stages, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                         texture.sampledLayout()});
            } else {
                const auto& st = std::get<StorageTextureBindingLayout>(l.layout);
                if (!(v.usage() & TextureUsage::StorageBinding))
                    return at + texture.describe() + " is not a STORAGE_BINDING";
                if (v.dimension() != st.viewDimension)
                    return at + "the view is " + std::string(nameOf(v.dimension())) + ", the layout " +
                           std::string(nameOf(st.viewDimension));
                if (v.format() != st.format)
                    return at + "the view is " + std::string(nameOf(v.format())) + ", the layout " +
                           std::string(nameOf(st.format));
                if (v.range().mips != 1) return at + "a storage texture's view has one mip level";
                const bool reads = st.access != StorageTextureAccess::WriteOnly;
                const bool writes = st.access != StorageTextureAccess::ReadOnly;
                if (stages != 0)
                    textures_.push_back({*view, writes ? Use::Storage : Use::StorageRead, stages,
                                         (reads ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT : VkAccessFlags2{0}) |
                                             (writes ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : VkAccessFlags2{0}),
                                         VK_IMAGE_LAYOUT_GENERAL});
            }
        }
    }
    return {};
}

void GPUBindGroup::write() {
    // A group may name what is destroyed: it is valid, and submitting it is the error.
    for (const BindGroupEntry& e : entries_) {
        if (const auto* b = std::get_if<BufferBinding>(&e.resource); b && b->buffer->vk() == VK_NULL_HANDLE) return;
        if (const auto* v = std::get_if<std::shared_ptr<GPUTextureView>>(&e.resource); v && !(*v)->texture().image())
            return;
        if (const auto* x = std::get_if<std::shared_ptr<GPUExternalTexture>>(&e.resource);
            x && !(*x)->plane(0)->texture().image())
            return;
    }
    sets_ = layout_->sets();
    set_ = sets_->take();
    if (set_ == VK_NULL_HANDLE) {
        setValid(false);
        device().error(ErrorFilter::OutOfMemory, "createBindGroup: no memory for " + describe());
        return;
    }
    std::vector<VkDescriptorBufferInfo> bufferInfos(entries_.size());
    std::vector<VkDescriptorImageInfo> imageInfos(entries_.size() * 2);   // the second half: external second planes
    std::vector<VkWriteDescriptorSet> writes;
    for (size_t i = 0; i < entries_.size(); ++i) {
        const BindGroupEntry& e = entries_[i];
        const BindGroupLayoutEntry& l = layout_->entries()[i];
        if (const auto* x = std::get_if<std::shared_ptr<GPUExternalTexture>>(&e.resource)) {
            const spirv::ExternalBindings more = spirv::externalBindings(e.binding);
            VkDescriptorImageInfo* planes[2] = {&imageInfos[i], &imageInfos[entries_.size() + i]};
            for (int k = 0; k < 2; ++k) {
                GPUTextureView& v = *(*x)->plane(k);
                *planes[k] = {VK_NULL_HANDLE, v.boundView(TextureUsage::TextureBinding), v.texture().sampledLayout()};
                if (planes[k]->imageView == VK_NULL_HANDLE) return setValid(false);
                VkWriteDescriptorSet w{};
                w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                w.dstSet = set_;
                w.dstBinding = k == 0 ? e.binding : more.plane1;
                w.descriptorCount = 1;
                w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                w.pImageInfo = planes[k];
                writes.push_back(w);
            }
            bufferInfos[i] = {(*x)->params()->vk(), 0, (*x)->params()->size()};
            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = set_;
            w.dstBinding = more.params;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            w.pBufferInfo = &bufferInfos[i];
            writes.push_back(w);
            continue;
        }
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set_;
        w.dstBinding = e.binding;
        w.descriptorCount = 1;
        w.descriptorType = descriptorType(l);
        if (const auto* b = std::get_if<BufferBinding>(&e.resource)) {
            bufferInfos[i] = {b->buffer->vk(), b->offset, *b->size};
            w.pBufferInfo = &bufferInfos[i];
        } else {
            if (const auto* s = std::get_if<std::shared_ptr<GPUSampler>>(&e.resource)) {
                imageInfos[i].sampler = (*s)->vk();
            } else {
                GPUTextureView& v = *std::get<std::shared_ptr<GPUTextureView>>(e.resource);
                const bool sampled = std::holds_alternative<TextureBindingLayout>(l.layout);
                imageInfos[i].imageView =
                    v.boundView(sampled ? TextureUsage::TextureBinding : TextureUsage::StorageBinding);
                imageInfos[i].imageLayout = sampled ? v.texture().sampledLayout() : VK_IMAGE_LAYOUT_GENERAL;
                if (imageInfos[i].imageView == VK_NULL_HANDLE) {
                    setValid(false);
                    return;
                }
            }
            w.pImageInfo = &imageInfos[i];
        }
        writes.push_back(w);
    }
    render::updateDescriptorSetsChecked(device().vk(), static_cast<uint32_t>(writes.size()), writes.data());
}

} // namespace bro::webgpu
