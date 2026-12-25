#include "webgpu/gpu/device.h"

#include "render/vulkan_context.h"
#include "util/log.h"
#include "webgpu/gpu/encoders.h"
#include "webgpu/gpu/external_texture.h"
#include "webgpu/gpu/indirect_kernel.h"
#include "webgpu/gpu/pipelines.h"
#include "webgpu/gpu/timestamp_kernel.h"

#include <algorithm>
#include <bit>

namespace bro::webgpu {

// ------------------------------------------------------------------- GPUObject

GPUObject::GPUObject(std::shared_ptr<GPUDevice> device, const char* kind, std::string label)
    : device_(std::move(device)), kind_(kind), label_(std::move(label)) {
    device_->objects_.insert(this);
}

GPUObject::~GPUObject() { device_->objects_.erase(this); }

std::string GPUObject::describe() const {
    return label_.empty() ? std::string(kind_) + " (no label)" : std::string(kind_) + " \"" + label_ + "\"";
}

// ------------------------------------------------------------------ GPUAdapter

std::shared_ptr<GPUAdapter> GPUAdapter::request(render::VulkanContext& context, const FeatureSet& shaderFeatures) {
    if (!context.isValid() || !context.hasSynchronization2() || context.queue().isDeviceLost()) return nullptr;
    return std::make_shared<GPUAdapter>(context, shaderFeatures);
}

GPUAdapter::GPUAdapter(render::VulkanContext& context, const FeatureSet& shaderFeatures)
    : context_(context), features_(adapterFeatures(context, shaderFeatures)), limits_(adapterLimits(context)) {
    const VkPhysicalDeviceProperties& p = context.deviceProperties();
    switch (p.vendorID) {
    case 0x10DE: info_.vendor = "nvidia"; break;
    case 0x1002: info_.vendor = "amd"; break;
    case 0x8086: info_.vendor = "intel"; break;
    case 0x106B: info_.vendor = "apple"; break;
    case 0x13B5: info_.vendor = "arm"; break;
    case 0x5143: info_.vendor = "qualcomm"; break;
    case 0x10005: info_.vendor = "mesa"; break;
    default: break;
    }
    info_.description = p.deviceName;
    info_.isFallbackAdapter = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    VkPhysicalDeviceVulkan13Properties v13{};
    v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES;
    VkPhysicalDeviceProperties2 props{};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props.pNext = &v13;
    vkGetPhysicalDeviceProperties2(context.physicalDevice(), &props);
    if (v13.minSubgroupSize != 0) info_.subgroupMinSize = v13.minSubgroupSize;
    if (v13.maxSubgroupSize != 0) info_.subgroupMaxSize = v13.maxSubgroupSize;
}

DeviceRequest GPUAdapter::requestDevice(const DeviceDescriptor& d) {
    const auto refuse = [](DeviceRequest::Failure failure, std::string message) {
        return DeviceRequest{nullptr, failure, "requestDevice: " + std::move(message)};
    };
    FeatureSet features{FeatureName::CoreFeaturesAndLimits};
    for (FeatureName f : d.requiredFeatures) {
        if (!features_.has(f))
            return refuse(DeviceRequest::Failure::TypeError, "the adapter has no " + std::string(nameOf(f)));
        features.add(f);
        if (f == FeatureName::TextureCompressionBCSliced3D) features.add(FeatureName::TextureCompressionBC);
        if (f == FeatureName::TextureFormatsTier1) features.add(FeatureName::RG11B10UfloatRenderable);
    }
    if (consumed_) return refuse(DeviceRequest::Failure::OperationError, "the adapter has given its device already");

    Limits limits;
    // (Never past what the device has, should that be less than the standard's least.)
    for (const LimitInfo& info : limitInfos()) {
        const uint64_t has = limits_.*info.member;
        uint64_t& value = limits.*info.member;
        value = info.cls == LimitClass::Maximum ? std::min(value, has) : std::max(value, has);
    }
    for (const auto& [name, wanted] : d.requiredLimits) {
        const LimitInfo* info = findLimit(name);
        if (!info) return refuse(DeviceRequest::Failure::OperationError, "there is no limit \"" + name + "\"");
        const uint64_t has = limits_.*info->member;
        uint64_t& value = limits.*info->member;
        if (info->cls == LimitClass::Maximum) {
            if (wanted > has)
                return refuse(DeviceRequest::Failure::OperationError,
                              name + " " + std::to_string(wanted) + " is more than the adapter's " + std::to_string(has));
            value = std::max(value, wanted);
        } else {
            if (wanted < has || !std::has_single_bit(wanted) || wanted > (uint64_t{1} << 31))
                return refuse(DeviceRequest::Failure::OperationError,
                              name + " " + std::to_string(wanted) + " is not a power of two from the adapter's " +
                                  std::to_string(has));
            value = std::min(value, wanted);
        }
    }
    consumed_ = true;
    DeviceRequest out;
    out.device = std::make_shared<GPUDevice>(context_, d, features, limits, info_);
    if (context_.queue().isDeviceLost()) out.device->lose(DeviceLostReason::Unknown, "the GPU was lost");
    return out;
}

// ------------------------------------------------------------------- GPUDevice

GPUDevice::GPUDevice(render::VulkanContext& context, const DeviceDescriptor& d, const FeatureSet& features,
                     const Limits& limits, const AdapterInfo& info)
    : context_(context), label_(d.label), features_(features), limits_(limits), info_(info),
      queue_(std::make_unique<GPUQueue>(*this)), worker_(std::make_unique<PipelineWorker>()) {
    queue_->setLabel(d.queueLabel);
    // What is recorded goes out with its frame (VulkanFrames).
    frameEndHook_ = context_.frames().addFrameEndHook([this] { queue_->flush(); });
}

GPUDevice::~GPUDevice() {
    // (Nothing it made is left: these waited for the queue alone.)
    std::vector<Waiting> waiting = std::move(waiting_);
    waiting_.clear();
    release();
    for (Waiting& w : waiting) w.done(false);
}

VkDevice GPUDevice::vk() const { return context_.device(); }

std::shared_ptr<GPUQueue> GPUDevice::queue() { return {shared_from_this(), queue_.get()}; }

bool GPUDevice::allows(TextureFormat format) const {
    if (format == TextureFormat::Undefined || format >= TextureFormat::Count) return false;
    const auto& feature = formatInfo(format).feature;
    return !feature || has(*feature);
}

void GPUDevice::release() {
    if (released_) return;
    released_ = true;
    worker_->cancel();
    // (Letting go of one object can end another.)
    const std::vector<GPUObject*> all(objects_.begin(), objects_.end());
    for (GPUObject* object : all)
        if (objects_.count(object)) object->releaseNative();
    queue_->flush();
    context_.frames().removeFrameEndHook(frameEndHook_);
    timestampKernel_.reset();
    indirectKernel_.reset();
    if (emptySetLayout_ != VK_NULL_HANDLE)
        defer([vk = vk(), layout = emptySetLayout_] { vkDestroyDescriptorSetLayout(vk, layout, nullptr); });
    emptySetLayout_ = VK_NULL_HANDLE;
}

void GPUDevice::destroy() {
    if (released_) return;
    const auto self = shared_from_this();
    lose(DeviceLostReason::Destroyed, "the device was destroyed");
    release();
    worker_->collect();
}

void GPUDevice::lose(DeviceLostReason reason, std::string message) {
    if (lost_) return;
    queue_->flush();
    lost_ = DeviceLostInfo{reason, std::move(message)};
    std::vector<Waiting> waiting = std::move(waiting_);
    waiting_.clear();
    for (Waiting& w : waiting) w.done(false);
    auto handlers = std::move(onLost_);
    onLost_.clear();
    for (auto& handler : handlers) handler(*lost_);
}

void GPUDevice::whenLost(std::function<void(const DeviceLostInfo&)> handler) {
    if (lost_) handler(*lost_);
    else onLost_.push_back(std::move(handler));
}

void GPUDevice::tick() {
    const auto self = shared_from_this();
    if (!lost_ && context_.queue().isDeviceLost()) lose(DeviceLostReason::Unknown, "the GPU was lost");
    worker_->collect();
    if (waiting_.empty()) return;
    // A callback may wait for more: that is for the next turn.
    std::vector<Waiting> done, still;
    for (Waiting& w : waiting_) (lost_ || context_.queue().isComplete(w.ticket) ? done : still).push_back(std::move(w));
    waiting_ = std::move(still);
    for (Waiting& w : done) w.done(!lost_);
}

bool GPUDevice::waiting() const { return !waiting_.empty() || worker_->busy(); }

void GPUDevice::finish() {
    const uint64_t ticket = queue_->flush();
    if (ticket != 0) context_.queue().wait(ticket);
    worker_->drain();
    tick();
}

void GPUDevice::whenComplete(uint64_t ticket, std::function<void(bool)> done) {
    if (lost_) done(false);
    else waiting_.push_back({ticket, std::move(done)});
}

void GPUDevice::defer(std::function<void()> destroy) { context_.frames().defer(std::move(destroy)); }

// ---------------------------------------------------------------- Errors

void GPUDevice::error(ErrorFilter type, std::string message) {
    if (lost_) return;
    GPUError e{type, std::move(message)};
    if (captured_) {
        captured_->push_back(std::move(e));
        return;
    }
    for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
        if (scope->filter != type) continue;
        if (!scope->error) scope->error = std::move(e);
        return;
    }
    if (onUncaptured_) onUncaptured_(e);
    else LOG_WARN("WebGPU: %s", e.message.c_str());
}

void GPUDevice::pushErrorScope(ErrorFilter filter) { scopes_.push_back({filter, std::nullopt}); }

std::optional<GPUError> GPUDevice::popErrorScope(bool* empty) {
    if (empty) *empty = scopes_.empty() && !lost_;
    if (scopes_.empty()) return std::nullopt;
    std::optional<GPUError> error = std::move(scopes_.back().error);
    scopes_.pop_back();
    if (lost_) return std::nullopt;
    return error;
}

std::optional<GPUError> GPUDevice::capture(const std::function<void()>& fn) {
    std::vector<GPUError> errors;
    std::vector<GPUError>* const outer = captured_;
    captured_ = &errors;
    fn();
    captured_ = outer;
    if (errors.empty()) return std::nullopt;
    return std::move(errors.front());
}

bool GPUDevice::usable(const GPUObject* object, const char* what, std::string& why) const {
    if (!object) why = std::string(what) + " is missing";
    else if (&object->device() != this) why = std::string(what) + ", " + object->describe() + ", is another device's";
    else if (!object->valid()) why = std::string(what) + ", " + object->describe() + ", is invalid";
    else return true;
    return false;
}

VkDescriptorSetLayout GPUDevice::emptySetLayout() {
    if (emptySetLayout_ == VK_NULL_HANDLE) {
        VkDescriptorSetLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        if (vkCreateDescriptorSetLayout(vk(), &info, nullptr, &emptySetLayout_) != VK_SUCCESS)
            emptySetLayout_ = VK_NULL_HANDLE;
    }
    return emptySetLayout_;
}

TimestampKernel& GPUDevice::timestampKernel() {
    if (!timestampKernel_) timestampKernel_ = std::make_unique<TimestampKernel>(context_);
    return *timestampKernel_;
}

IndirectKernel& GPUDevice::indirectKernel() {
    if (!indirectKernel_) indirectKernel_ = std::make_unique<IndirectKernel>(context_);
    return *indirectKernel_;
}

// ---------------------------------------------------------------- What it makes

std::shared_ptr<GPUBuffer> GPUDevice::createBuffer(const BufferDescriptor& d) {
    if (d.mappedAtCreation && d.size % 4 != 0) return nullptr;
    auto buffer = std::make_shared<GPUBuffer>(shared_from_this(), d);
    if (d.mappedAtCreation && !buffer->mappedAtCreation()) return nullptr;
    return buffer;
}
std::shared_ptr<GPUTexture> GPUDevice::createTexture(const TextureDescriptor& d) {
    return std::make_shared<GPUTexture>(shared_from_this(), d);
}
std::shared_ptr<GPUSampler> GPUDevice::createSampler(const SamplerDescriptor& d) {
    return std::make_shared<GPUSampler>(shared_from_this(), d);
}
std::shared_ptr<GPUBindGroupLayout> GPUDevice::createBindGroupLayout(const BindGroupLayoutDescriptor& d) {
    return std::make_shared<GPUBindGroupLayout>(shared_from_this(), d);
}
std::shared_ptr<GPUPipelineLayout> GPUDevice::createPipelineLayout(const PipelineLayoutDescriptor& d) {
    return std::make_shared<GPUPipelineLayout>(shared_from_this(), d);
}
std::shared_ptr<GPUBindGroup> GPUDevice::createBindGroup(const BindGroupDescriptor& d) {
    return std::make_shared<GPUBindGroup>(shared_from_this(), d);
}
std::shared_ptr<GPUShaderModule> GPUDevice::createShaderModule(ShaderModuleDescriptor d) {
    return std::make_shared<GPUShaderModule>(shared_from_this(), std::move(d));
}
std::shared_ptr<GPUQuerySet> GPUDevice::createQuerySet(const QuerySetDescriptor& d) {
    return std::make_shared<GPUQuerySet>(shared_from_this(), d);
}
std::shared_ptr<GPUExternalTexture> GPUDevice::importExternalTexture(const ExternalTextureDescriptor& d) {
    return std::make_shared<GPUExternalTexture>(shared_from_this(), d);
}
std::shared_ptr<GPUCommandEncoder> GPUDevice::createCommandEncoder(const std::string& label) {
    return std::make_shared<GPUCommandEncoder>(shared_from_this(), label);
}
std::shared_ptr<GPURenderBundleEncoder> GPUDevice::createRenderBundleEncoder(const RenderBundleEncoderDescriptor& d) {
    return std::make_shared<GPURenderBundleEncoder>(shared_from_this(), d);
}

namespace {

template <class Pipeline, class Descriptor>
std::shared_ptr<Pipeline> buildNow(GPUDevice& device, const Descriptor& d) {
    auto pipeline = std::make_shared<Pipeline>(device.shared_from_this(), d);
    if (pipeline->checked())
        if (std::string why = pipeline->finishBuild(pipeline->build()); !why.empty())
            device.error(ErrorFilter::Internal, std::move(why));
    return pipeline;
}

template <class Pipeline, class Descriptor>
void buildLater(GPUDevice& device, PipelineWorker& worker, const Descriptor& d,
                std::function<void(std::shared_ptr<Pipeline>, GPUError)> done) {
    std::shared_ptr<Pipeline> pipeline;
    std::optional<GPUError> error =
        device.capture([&] { pipeline = std::make_shared<Pipeline>(device.shared_from_this(), d); });
    if (error) return done(nullptr, std::move(*error));
    // On a lost device the promise resolves all the same, to a pipeline of no use.
    if (!pipeline->checked()) return done(std::move(pipeline), {});
    worker.compile(pipeline, [pipeline, done = std::move(done)](VkResult result) {
        std::string why = pipeline->finishBuild(result);
        if (why.empty() || pipeline->device().lost()) done(pipeline, {});
        else done(nullptr, {ErrorFilter::Internal, std::move(why)});
    });
}

} // namespace

std::shared_ptr<GPUComputePipeline> GPUDevice::createComputePipeline(const ComputePipelineDescriptor& d) {
    return buildNow<GPUComputePipeline>(*this, d);
}
std::shared_ptr<GPURenderPipeline> GPUDevice::createRenderPipeline(const RenderPipelineDescriptor& d) {
    return buildNow<GPURenderPipeline>(*this, d);
}
void GPUDevice::createComputePipelineAsync(const ComputePipelineDescriptor& d,
                                           std::function<void(std::shared_ptr<GPUComputePipeline>, GPUError)> done) {
    buildLater<GPUComputePipeline>(*this, *worker_, d, std::move(done));
}
void GPUDevice::createRenderPipelineAsync(const RenderPipelineDescriptor& d,
                                          std::function<void(std::shared_ptr<GPURenderPipeline>, GPUError)> done) {
    buildLater<GPURenderPipeline>(*this, *worker_, d, std::move(done));
}

} // namespace bro::webgpu
