// Shader modules, what every pipeline shares (entry points, overrides, the
// layout), compute pipelines and the threads that compile.

#include "webgpu/gpu/pipelines.h"

#include "render/vulkan_context.h"
#include "render/vulkan_pipeline_cache.h"
#include "util/main_loop_wake.h"
#include "webgpu/gpu/half.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <map>

namespace bro::webgpu {

namespace {

// `value` as the specialization data of `type`; false when it has no such value.
bool encode(ScalarType type, double value, uint8_t out[4], size_t& bytes) {
    bytes = 4;
    if (!std::isfinite(value)) return false;
    switch (type) {
    case ScalarType::Bool: {
        const uint32_t v = value != 0.0 ? 1u : 0u;
        std::memcpy(out, &v, 4);
        return true;
    }
    case ScalarType::Sint32: {
        if (value < -2147483648.0 || value > 2147483647.0) return false;
        const auto v = static_cast<int32_t>(value);
        std::memcpy(out, &v, 4);
        return true;
    }
    case ScalarType::Uint32: {
        if (value < 0.0 || value > 4294967295.0) return false;
        const auto v = static_cast<uint32_t>(value);
        std::memcpy(out, &v, 4);
        return true;
    }
    case ScalarType::Float32: {
        if (std::fabs(value) > static_cast<double>(FLT_MAX)) return false;
        const auto v = static_cast<float>(value);
        std::memcpy(out, &v, 4);
        return true;
    }
    case ScalarType::Float16: {
        if (std::fabs(value) > 65504.0) return false;
        const uint16_t v = toHalf(value);
        std::memcpy(out, &v, 2);
        bytes = 2;
        return true;
    }
    }
    return false;
}

const char* stageName(uint32_t stage) {
    return stage == ShaderStage::Vertex ? "vertex" : stage == ShaderStage::Fragment ? "fragment" : "compute";
}

// What a layout made for `r` alone says of it. `filtered`: a texture sampled with a filtering sampler.
BindGroupLayoutEntry entryFor(const ShaderResource& r, uint32_t visibility, bool filtered) {
    BindGroupLayoutEntry e;
    e.binding = r.binding;
    e.visibility = visibility;
    switch (r.kind) {
    case ShaderResource::Kind::Buffer: e.layout = BufferBindingLayout{r.bufferType, false, r.minBindingSize}; break;
    case ShaderResource::Kind::Sampler:
        e.layout = SamplerBindingLayout{r.comparison ? SamplerBindingType::Comparison : SamplerBindingType::Filtering};
        break;
    case ShaderResource::Kind::Texture: {
        TextureSampleType type = r.sampleType;
        if (type == TextureSampleType::Float && (!filtered || r.multisampled)) type = TextureSampleType::UnfilterableFloat;
        e.layout = TextureBindingLayout{type, r.viewDimension, r.multisampled};
        break;
    }
    case ShaderResource::Kind::StorageTexture:
        e.layout = StorageTextureBindingLayout{r.access, r.storageFormat, r.viewDimension};
        break;
    case ShaderResource::Kind::ExternalTexture: e.layout = ExternalTextureBindingLayout{}; break;
    }
    return e;
}

// Whether `have` and `add`, two stages' uses of one binding, make one entry: then `have` is it.
bool mergeEntry(BindGroupLayoutEntry& have, const BindGroupLayoutEntry& add) {
    have.visibility |= add.visibility;
    if (auto* b = std::get_if<BufferBindingLayout>(&have.layout)) {
        const auto* o = std::get_if<BufferBindingLayout>(&add.layout);
        if (!o || o->type != b->type) return false;
        b->minBindingSize = std::max(b->minBindingSize, o->minBindingSize);
        return true;
    }
    if (auto* t = std::get_if<TextureBindingLayout>(&have.layout)) {
        const auto* o = std::get_if<TextureBindingLayout>(&add.layout);
        if (!o || o->viewDimension != t->viewDimension || o->multisampled != t->multisampled) return false;
        if (o->sampleType == TextureSampleType::Float && t->sampleType == TextureSampleType::UnfilterableFloat)
            t->sampleType = TextureSampleType::Float;
        else if (o->sampleType != t->sampleType && !(t->sampleType == TextureSampleType::Float &&
                                                    o->sampleType == TextureSampleType::UnfilterableFloat))
            return false;
        return true;
    }
    return have.layout == add.layout;
}

// Whether the layout's entry can hold the shader's variable; empty, or why not.
std::string fits(const BindGroupLayoutEntry& e, const ShaderResource& r) {
    switch (r.kind) {
    case ShaderResource::Kind::Buffer: {
        const auto* b = std::get_if<BufferBindingLayout>(&e.layout);
        if (!b) return "the shader has a buffer there";
        if (b->type != r.bufferType)
            return "the shader's buffer is " + std::string(nameOf(r.bufferType)) + ", the layout's " +
                   std::string(nameOf(b->type));
        if (b->minBindingSize != 0 && b->minBindingSize < r.minBindingSize)
            return "the shader needs " + std::to_string(r.minBindingSize) + " bytes, the layout's minBindingSize is " +
                   std::to_string(b->minBindingSize);
        return {};
    }
    case ShaderResource::Kind::Sampler: {
        const auto* s = std::get_if<SamplerBindingLayout>(&e.layout);
        if (!s) return "the shader has a sampler there";
        if ((s->type == SamplerBindingType::Comparison) != r.comparison)
            return "the shader and the layout do not agree on a comparison sampler";
        return {};
    }
    case ShaderResource::Kind::Texture: {
        const auto* t = std::get_if<TextureBindingLayout>(&e.layout);
        if (!t) return "the shader has a texture there";
        if (t->viewDimension != r.viewDimension || t->multisampled != r.multisampled)
            return "the shader's texture is " + std::string(r.multisampled ? "multisampled " : "") +
                   std::string(nameOf(r.viewDimension)) + ", the layout's " +
                   std::string(t->multisampled ? "multisampled " : "") + std::string(nameOf(t->viewDimension));
        const bool isFloat = r.sampleType == TextureSampleType::Float ||
                             r.sampleType == TextureSampleType::UnfilterableFloat;
        const bool ok = isFloat ? t->sampleType == TextureSampleType::Float ||
                                      t->sampleType == TextureSampleType::UnfilterableFloat ||
                                      t->sampleType == TextureSampleType::Depth
                                : t->sampleType == r.sampleType;
        if (!ok)
            return "the shader's texture is " + std::string(nameOf(r.sampleType)) + ", the layout's " +
                   std::string(nameOf(t->sampleType));
        return {};
    }
    case ShaderResource::Kind::StorageTexture: {
        const auto* s = std::get_if<StorageTextureBindingLayout>(&e.layout);
        if (!s) return "the shader has a storage texture there";
        if (s->access != r.access || s->format != r.storageFormat || s->viewDimension != r.viewDimension)
            return "the shader's storage texture is " + std::string(nameOf(r.viewDimension)) + " " +
                   std::string(nameOf(r.storageFormat)) + " " + std::string(nameOf(r.access)) + ", the layout's " +
                   std::string(nameOf(s->viewDimension)) + " " + std::string(nameOf(s->format)) + " " +
                   std::string(nameOf(s->access));
        return {};
    }
    case ShaderResource::Kind::ExternalTexture:
        return std::holds_alternative<ExternalTextureBindingLayout>(e.layout)
                   ? std::string()
                   : "the shader has an external texture there";
    }
    return {};
}

} // namespace

// ------------------------------------------------------------- GPUShaderModule

GPUShaderModule::GPUShaderModule(std::shared_ptr<GPUDevice> dev, ShaderModuleDescriptor d)
    : GPUObject(std::move(dev), "ShaderModule", std::move(d.label)), reflection_(std::move(d.reflection)),
      messages_(std::move(d.messages)) {
    if (device().lost()) return;
    for (const CompilationMessage& m : messages_) {
        if (m.type != CompilationMessageType::Error) continue;
        std::string text = "createShaderModule: " + describe() + ": ";
        if (m.lineNum) text += std::to_string(m.lineNum) + ":" + std::to_string(m.linePos) + ": ";
        device().validationError(text + m.message);
        return;
    }
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = d.spirv.size() * sizeof(uint32_t);
    info.pCode = d.spirv.data();
    if (d.spirv.empty() || vkCreateShaderModule(device().vk(), &info, nullptr, &module_) != VK_SUCCESS) {
        module_ = VK_NULL_HANDLE;
        device().error(ErrorFilter::Internal, "createShaderModule: the device refused " + describe());
        return;
    }
    setValid(true);
}

GPUShaderModule::~GPUShaderModule() { releaseNative(); }

void GPUShaderModule::releaseNative() {
    // No command uses a module; the pipelines made of it hold it while they are built.
    if (module_ != VK_NULL_HANDLE) vkDestroyShaderModule(device().vk(), module_, nullptr);
    module_ = VK_NULL_HANDLE;
}

// --------------------------------------------------------------- PipelineStage

void PipelineStage::fill(VkPipelineShaderStageCreateInfo& out, VkSpecializationInfo& spec) const {
    out = {};
    out.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    out.stage = entry->stage == ShaderStage::Vertex     ? VK_SHADER_STAGE_VERTEX_BIT
                : entry->stage == ShaderStage::Fragment ? VK_SHADER_STAGE_FRAGMENT_BIT
                                                        : VK_SHADER_STAGE_COMPUTE_BIT;
    out.module = module->vk();
    out.pName = entry->name.c_str();
    if (!specEntries.empty()) {
        spec.mapEntryCount = static_cast<uint32_t>(specEntries.size());
        spec.pMapEntries = specEntries.data();
        spec.dataSize = specData.size();
        spec.pData = specData.data();
        out.pSpecializationInfo = &spec;
    }
}

// ---------------------------------------------------------------- PipelineBase

void PipelineBase::releaseNative() {
    if (pipeline_ == VK_NULL_HANDLE) return;
    const VkDevice vk = device().vk();
    device().defer([vk, pipeline = pipeline_] { vkDestroyPipeline(vk, pipeline, nullptr); });
    pipeline_ = VK_NULL_HANDLE;
}

std::string PipelineBase::finishBuild(VkResult result) {
    if (result != VK_SUCCESS) {
        pipeline_ = VK_NULL_HANDLE;
        return "the device could not build " + describe() + " (" + std::to_string(static_cast<int>(result)) + ")";
    }
    setValid(!device().lost());
    if (device().lost()) releaseNative();
    return {};
}

std::shared_ptr<GPUBindGroupLayout> PipelineBase::getBindGroupLayout(uint32_t index) {
    auto self = device().shared_from_this();
    if (device().lost()) return std::make_shared<GPUBindGroupLayout>(self, GPUBindGroupLayout::Invalid{});
    if (!layout_ || !valid() || index >= layout_->groupCount()) {
        device().validationError("getBindGroupLayout: " + describe() +
                                 (valid() ? " has no group " + std::to_string(index) : std::string(" is invalid")));
        return std::make_shared<GPUBindGroupLayout>(self, GPUBindGroupLayout::Invalid{});
    }
    if (const auto& group = layout_->group(index)) return group;
    return std::make_shared<GPUBindGroupLayout>(self, BindGroupLayoutDescriptor{});
}

std::string PipelineBase::resolveStage(const ProgrammableStage& from, uint32_t stage, PipelineStage& out) {
    const std::string at = std::string(stageName(stage)) + ": ";
    std::string why;
    if (!device().usable(from.module.get(), "the shader module", why)) return at + why;
    out.module = from.module;
    const ShaderReflection& r = from.module->reflection();
    for (const ShaderEntryPoint& e : r.entryPoints) {
        if (e.stage != stage || (from.entryPoint && e.name != *from.entryPoint)) continue;
        if (out.entry) return at + "the module has several entry points of this stage, and none is named";
        out.entry = &e;
    }
    if (!out.entry)
        return at + "the module has no entry point of this stage" +
               (from.entryPoint ? " named \"" + *from.entryPoint + "\"" : std::string());

    for (const auto& [key, value] : from.constants) {
        const auto it = std::find_if(r.overrides.begin(), r.overrides.end(),
                                     [k = &key](const ShaderOverride& o) { return o.key == *k; });
        if (it == r.overrides.end()) return at + "the module has no override \"" + key + "\"";
        uint8_t data[4]{};
        size_t bytes = 0;
        if (!encode(it->type, value, data, bytes))
            return at + std::to_string(value) + " is no value of the override \"" + key + "\"";
        const auto index = static_cast<uint32_t>(it - r.overrides.begin());
        if (std::any_of(out.values.begin(), out.values.end(), [&](const auto& v) { return v.first == index; }))
            return at + "the override \"" + key + "\" is given twice";
        out.values.emplace_back(index, value);
        out.specEntries.push_back({it->specId, static_cast<uint32_t>(out.specData.size()), bytes});
        out.specData.insert(out.specData.end(), data, data + 4);
    }
    for (uint32_t index : out.entry->overrides) {
        const bool given =
            std::any_of(out.values.begin(), out.values.end(), [&](const auto& v) { return v.first == index; });
        if (!given && !r.overrides[index].hasDefault)
            return at + "the override \"" + r.overrides[index].key + "\" has no value";
    }
    return {};
}

std::string PipelineBase::resolveLayout(const std::shared_ptr<GPUPipelineLayout>& explicitLayout,
                                        const std::vector<const PipelineStage*>& stages) {
    std::string why;
    if (explicitLayout) {
        if (!device().usable(explicitLayout.get(), "the layout", why)) return why;
        layout_ = explicitLayout;
    } else {
        std::map<uint32_t, std::map<uint32_t, BindGroupLayoutEntry>> groups;
        for (const PipelineStage* s : stages) {
            const ShaderReflection& r = s->module->reflection();
            for (uint32_t index : s->entry->resources) {
                const ShaderResource& res = r.resources[index];
                const bool filtered =
                    std::any_of(s->entry->sampledPairs.begin(), s->entry->sampledPairs.end(),
                                [&](const auto& p) { return p.texture == index; });
                const BindGroupLayoutEntry e = entryFor(res, s->entry->stage, filtered);
                auto [it, fresh] = groups[res.group].emplace(res.binding, e);
                if (!fresh && !mergeEntry(it->second, e))
                    return "the stages use @group(" + std::to_string(res.group) + ") @binding(" +
                           std::to_string(res.binding) + ") as different things";
            }
        }
        static uint64_t s_nextPipeline = 1;
        const uint64_t id = s_nextPipeline++;
        PipelineLayoutDescriptor d;
        d.label = label();
        const uint32_t count = groups.empty() ? 0 : groups.rbegin()->first + 1;
        if (count > device().limits().maxBindGroups) return "it uses more bind groups than maxBindGroups";
        for (uint32_t g = 0; g < count; ++g) {
            BindGroupLayoutDescriptor bg;
            bg.label = label();
            for (const auto& [binding, e] : groups[g]) bg.entries.push_back(e);
            d.bindGroupLayouts.push_back(
                std::make_shared<GPUBindGroupLayout>(device().shared_from_this(), bg, id));
        }
        layout_ = std::make_shared<GPUPipelineLayout>(device().shared_from_this(), d);
        if (!layout_->valid()) return "no layout can hold what it binds";
    }

    for (const PipelineStage* s : stages) {
        const ShaderReflection& r = s->module->reflection();
        const std::string at = std::string(stageName(s->entry->stage)) + ": ";
        const auto find = [&](const ShaderResource& res) -> const BindGroupLayoutEntry* {
            if (res.group >= layout_->groupCount() || !layout_->group(res.group)) return nullptr;
            return layout_->group(res.group)->entry(res.binding);
        };
        for (uint32_t index : s->entry->resources) {
            const ShaderResource& res = r.resources[index];
            const std::string name = at + "\"" + res.name + "\" at @group(" + std::to_string(res.group) +
                                     ") @binding(" + std::to_string(res.binding) + "): ";
            const BindGroupLayoutEntry* e = find(res);
            if (!e) return name + "the layout has no such binding";
            if (!(e->visibility & s->entry->stage)) return name + "the layout does not show it to this stage";
            if (std::string bad = fits(*e, res); !bad.empty()) return name + bad;
            const auto* b = std::get_if<BufferBindingLayout>(&e->layout);
            if (b && b->minBindingSize == 0 && res.minBindingSize > 0) {
                const auto it = std::find_if(minimumSizes_.begin(), minimumSizes_.end(), [&](const MinimumSize& m) {
                    return m.group == res.group && m.binding == res.binding;
                });
                if (it == minimumSizes_.end()) minimumSizes_.push_back({res.group, res.binding, res.minBindingSize});
                else it->size = std::max(it->size, res.minBindingSize);
            }
        }
        for (const ShaderEntryPoint::SampledPair& p : s->entry->sampledPairs) {
            const BindGroupLayoutEntry* te = find(r.resources[p.texture]);
            const BindGroupLayoutEntry* se = find(r.resources[p.sampler]);
            const auto* t = te ? std::get_if<TextureBindingLayout>(&te->layout) : nullptr;
            const auto* sampler = se ? std::get_if<SamplerBindingLayout>(&se->layout) : nullptr;
            if (t && sampler && sampler->type == SamplerBindingType::Filtering &&
                t->sampleType == TextureSampleType::UnfilterableFloat)
                return at + "\"" + r.resources[p.texture].name + "\" is unfilterable, and sampled with \"" +
                       r.resources[p.sampler].name + "\", a filtering sampler";
        }
    }
    return {};
}

// ---------------------------------------------------------- GPUComputePipeline

GPUComputePipeline::GPUComputePipeline(std::shared_ptr<GPUDevice> dev, const ComputePipelineDescriptor& d)
    : PipelineBase(std::move(dev), "ComputePipeline", d.label) {
    if (device().lost()) return;
    std::string why = resolveStage(d.compute, ShaderStage::Compute, stage_);
    if (why.empty()) why = resolveLayout(d.layout, {&stage_});
    if (why.empty()) {
        const Limits& l = device().limits();
        const ShaderEntryPoint& e = *stage_.entry;
        double size[3];
        for (size_t i = 0; i < 3; ++i) {
            size[i] = e.workgroupSize[i];
            for (const auto& [index, value] : stage_.values)
                if (e.workgroupSizeOverride[i] >= 0 && static_cast<uint32_t>(e.workgroupSizeOverride[i]) == index)
                    size[i] = std::trunc(value);
        }
        if (size[0] < 1 || size[1] < 1 || size[2] < 1 ||
            size[0] > static_cast<double>(l.maxComputeWorkgroupSizeX) ||
            size[1] > static_cast<double>(l.maxComputeWorkgroupSizeY) ||
            size[2] > static_cast<double>(l.maxComputeWorkgroupSizeZ) ||
            size[0] * size[1] * size[2] > static_cast<double>(l.maxComputeInvocationsPerWorkgroup))
            why = "the workgroup size is empty or more than the limits";
        else if (e.workgroupStorageBytes > l.maxComputeWorkgroupStorageSize)
            why = "its workgroup variables take more than maxComputeWorkgroupStorageSize";
    }
    if (!why.empty()) {
        device().validationError("createComputePipeline: " + describe() + ": " + why);
        return;
    }
    checked_ = true;
}

GPUComputePipeline::~GPUComputePipeline() { releaseNative(); }

VkResult GPUComputePipeline::build() {
    VkSpecializationInfo spec{};
    VkComputePipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.flags = render::pipelineStatsFlags();
    stage_.fill(info.stage, spec);
    info.layout = layout_->vk();
    const VkDevice vk = device().vk();
    const VkResult result =
        vkCreateComputePipelines(vk, device().context().pipelineCache(), 1, &info, nullptr, &pipeline_);
    if (result == VK_SUCCESS) render::logPipelineStats(vk, pipeline_, label());
    return result;
}

// -------------------------------------------------------------- PipelineWorker

PipelineWorker::~PipelineWorker() {
    cancel();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    work_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void PipelineWorker::compile(std::shared_ptr<PipelineBase> pipeline, std::function<void(VkResult)> done) {
    constexpr size_t kThreads = 4;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queued_.push_back({std::move(pipeline), std::move(done), VK_SUCCESS});
        if (threads_.size() < kThreads && threads_.size() < queued_.size() + running_)
            threads_.emplace_back([this] { run(); });
    }
    work_.notify_one();
}

void PipelineWorker::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        work_.wait(lock, [this] { return stop_ || !queued_.empty(); });
        if (stop_) return;
        Job job = std::move(queued_.front());
        queued_.pop_front();
        ++running_;
        lock.unlock();
        job.result = job.pipeline->build();
        lock.lock();
        // (Let go of on the thread that collects, not here.)
        finished_.push_back(std::move(job));
        --running_;
        idle_.notify_all();
        util::wakeMainLoop();
    }
}

bool PipelineWorker::busy() {
    std::lock_guard<std::mutex> lock(mutex_);
    return !queued_.empty() || !finished_.empty() || running_ != 0;
}

void PipelineWorker::collect() {
    std::vector<Job> done;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        done.swap(finished_);
    }
    for (Job& job : done) job.done(job.result);
}

void PipelineWorker::drain() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_.wait(lock, [this] { return queued_.empty() && running_ == 0; });
}

void PipelineWorker::cancel() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (Job& job : queued_) {
        job.result = VK_ERROR_DEVICE_LOST;
        finished_.push_back(std::move(job));
    }
    queued_.clear();
    idle_.wait(lock, [this] { return running_ == 0; });
}

} // namespace bro::webgpu
