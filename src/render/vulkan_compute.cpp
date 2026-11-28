#include "render/vulkan_compute.h"

#include "render/vulkan_context.h"
#include "render/vulkan_pipeline_cache.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <utility>

namespace bro::render {

namespace {

constexpr VkDeviceSize kBufferGranule = 256;
constexpr VkDeviceSize kDeferredReclaimBytes = 32ull * 1024 * 1024;
// Maximum dispatches recorded into one command buffer, so a long dispatch
// loop does not build one multi-second submission that trips the OS GPU
// watchdog (TDR: about 2 s on Windows, sooner on the GPU driving the display
// while it composites). The graphics stream submits each such buffer at
// once; the background stream seals it and submits its buffers one a
// submission when the frame releases them.
constexpr uint32_t kMaxDispatchesPerSubmit = 64;
// Timestamp queries for timed dispatches, two a dispatch, in a ring. 4096 at
// most: MoltenVK backs a pool with a Metal counter sample buffer of 32 KB at
// most, and a larger pool falls back to emulated stamps that time nothing.
constexpr uint32_t kTimedQueries = 4096;
// And for spans, two a span.
constexpr uint32_t kSpanQueries = 256;
// And for background submissions, two a submission.
constexpr uint32_t kBackgroundQueries = 128;

constexpr VkAccessFlags kComputeAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                         VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                                         VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
// (The indirect stage: where a counted dispatch reads its workgroup counts.)
constexpr VkPipelineStageFlags kComputeStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                                VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;

void memoryBarrier(VkCommandBuffer cmd, VkPipelineStageFlags srcStages, VkAccessFlags srcAccess,
                   VkPipelineStageFlags dstStages, VkAccessFlags dstAccess) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    vkCmdPipelineBarrier(cmd, srcStages, dstStages, 0, 1, &b, 0, nullptr, 0, nullptr);
}

void copyBufferChunked(VkCommandBuffer cmd, VkBuffer src, VkDeviceSize srcOffset,
                       VkBuffer dst, VkDeviceSize dstOffset, VkDeviceSize size) {
    constexpr VkDeviceSize kMaxCopyChunk = 1ull << 30;
    while (size > 0) {
        const VkDeviceSize chunk = std::min(size, kMaxCopyChunk);
        const VkBufferCopy copy{srcOffset, dstOffset, chunk};
        vkCmdCopyBuffer(cmd, src, dst, 1, &copy);
        srcOffset += chunk;
        dstOffset += chunk;
        size -= chunk;
    }
}

// Past this many ranges held since the last barrier, the next operation
// waits for all of them (the checks stay short).
constexpr size_t kMaxTrackedRanges = 1024;

bool fail(std::string* error, const std::string& msg) {
    if (error) *error = msg;
    return false;
}

// The queue a ticket is on: the background stream's is the async compute
// queue where there is one, else the graphics queue.
VulkanQueue& queueOf(VulkanContext& context, bool background) {
    VulkanQueue* async = background ? context.asyncComputeQueue() : nullptr;
    return async ? *async : context.queue();
}

void destroyComputeBufferDeferred(VulkanContext* ctx, const std::shared_ptr<ComputeOwner>& owner, VkDeviceSize cap,
                                  VkBuffer buffer, uint64_t alloc) {
    owner->deferred.push_back({buffer, alloc, cap});
    if (owner->deferredScheduled) return;
    owner->deferredScheduled = true;
    ctx->frames().defer([owner] { owner->drainDeferred(); });
}

} // namespace

void ComputeOwner::drainDeferred() {
    deferredScheduled = false;
    if (deferred.empty() || !context) return;
#if defined(__APPLE__)
    // MoltenVK's MVKDevice::encodeGPUAddressableBuffers binds every live
    // SHADER_DEVICE_ADDRESS VkBuffer into every BDA compute dispatch until
    // vkDestroyBuffer. Wait for any in-flight graphics or async-compute
    // submissions that could still reference its MTLBuffer before destroying it.
    if (const uint64_t gfxTicket = context->queue().lastSubmittedTicket()) context->queue().wait(gfxTicket);
    if (VulkanQueue* asyncQueue = context->asyncComputeQueue()) {
        if (const uint64_t compTicket = asyncQueue->lastSubmittedTicket()) asyncQueue->wait(compTicket);
    }
#endif
    auto items = std::move(deferred);
    deferred.clear();
    for (const DeferredFree& d : items) {
        deferredBytes = deferredBytes > d.bytes ? deferredBytes - d.bytes : 0;
        if (d.allocId != 0) context->destroyBuffer(d.buffer, d.allocId);
    }
}

// ---------------------------------------------------------------------------
// ComputeBuffer / ComputePipeline

ComputeBuffer::~ComputeBuffer() {
    releaseDeferred();
}

void ComputeBuffer::releaseDeferred() {
    if (!owner_ || !owner_->context) return;
    owner_->buffers.erase(this);
    if (buffer_ == VK_NULL_HANDLE && allocId_ == 0) return;
    VulkanContext* ctx = owner_->context;
    const VkBuffer buffer = buffer_;
    const uint64_t alloc = allocId_;
    const VkDeviceSize cap = capacity_;
    buffer_ = VK_NULL_HANDLE;
    allocId_ = 0;
    address_ = 0;
    size_ = 0;
    capacity_ = 0;
    owner_->deferredBytes += cap;
    destroyComputeBufferDeferred(ctx, owner_, cap, buffer, alloc);
}

void ComputeBuffer::markLayers(std::span<const uint32_t> parts, uint32_t layers) {
    if (layers == 0) return;
    ++layerCount_;
    if (layerStamps_.size() != layers) layerStamps_.assign(layers, layerCount_);
    for (uint32_t p : parts)
        if (p < layers) layerStamps_[p] = layerCount_;
}

void ComputeBuffer::release() {
    if (owner_ && owner_->context) owner_->context->destroyBuffer(buffer_, allocId_);
    buffer_ = VK_NULL_HANDLE;
    allocId_ = 0;
    address_ = 0;
}

ComputeReadback::~ComputeReadback() {
    if (!owner_ || !owner_->context) return;
    owner_->readbacks.erase(this);
    if (buffer_ == VK_NULL_HANDLE && allocId_ == 0) return;
    VulkanContext* ctx = owner_->context;
    owner_->deferredBytes += size_;
    destroyComputeBufferDeferred(ctx, owner_, size_, buffer_, allocId_);
}

void ComputeReadback::release() {
    if (owner_ && owner_->context) owner_->context->destroyBuffer(buffer_, allocId_);
    buffer_ = VK_NULL_HANDLE;
    allocId_ = 0;
    mapped_ = nullptr;
}

bool ComputeOwner::backgroundSerialComplete(uint64_t serial) {
    if (serial <= backgroundCompleted) return true;
    if (serial > backgroundSubmitted || !context) return false;
    VulkanQueue& q = queueOf(*context, true);
    while (!backgroundSubmits.empty()) {
        const BackgroundSubmit& f = backgroundSubmits.front();
        if (f.ticket && !q.isComplete(f.ticket)) break;
        backgroundCompleted = f.lastSerial;
        backgroundSubmits.pop_front();
    }
    return serial <= backgroundCompleted;
}

uint64_t ComputeOwner::backgroundTicket(uint64_t serial) {
    if (serial <= backgroundCompleted) return 0;
    for (const BackgroundSubmit& f : backgroundSubmits)
        if (f.lastSerial >= serial) return f.ticket;
    return 0;
}

bool ComputeReadback::ready() const {
    if (!owner_ || !owner_->context || buffer_ == VK_NULL_HANDLE) return false;
    return background_ ? owner_->backgroundSerialComplete(ticket_)
                       : queueOf(*owner_->context, false).isComplete(ticket_);
}

ComputeSpan::~ComputeSpan() {
    // Its queries are reset where the next span begins, after this one's.
    if (owner_ && owner_->context) owner_->freeSpans.push_back(query_);
}

bool ComputeSpan::ready() const {
    if (!owner_ || !owner_->context || !ticket_) return false;
    return background_ ? owner_->backgroundSerialComplete(ticket_)
                       : queueOf(*owner_->context, false).isComplete(ticket_);
}

double ComputeSpan::ms() const {
    if (ms_ < 0.0 && !crossed_ && ready()) {
        uint64_t stamps[2] = {0, 0};
        if (vkGetQueryPoolResults(owner_->context->device(), owner_->spanPool, query_, 2, sizeof(stamps), stamps,
                                  sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            ms_ = static_cast<double>((stamps[1] - stamps[0]) & owner_->timestampMask) * owner_->timestampNs * 1e-6;
    }
    return ms_;
}

ComputePipeline::~ComputePipeline() {
    if (!owner_ || !owner_->context) return;
    owner_->pipelines.erase(this);
    VulkanContext* ctx = owner_->context;
    ctx->frames().defer([dev = ctx->device(), layout = layout_, pipeline = pipeline_] {
        vkDestroyPipeline(dev, pipeline, nullptr);
        vkDestroyPipelineLayout(dev, layout, nullptr);
    });
}

void ComputePipeline::release() {
    if (owner_ && owner_->context) {
        vkDestroyPipeline(owner_->context->device(), pipeline_, nullptr);
        vkDestroyPipelineLayout(owner_->context->device(), layout_, nullptr);
    }
    pipeline_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
}

// ---------------------------------------------------------------------------
// VulkanCompute

VulkanCompute::~VulkanCompute() { shutdown(); }

bool VulkanCompute::init(VulkanContext& context) {
    context_ = &context;
    owner_ = std::make_shared<ComputeOwner>();
    owner_->context = &context;
    // A frame's command buffers never outlive it: what is open goes now,
    // the background after the frame's graphics (when the present has not
    // released it already).
    frameHook_ = context.frames().addFrameEndHook([this] {
        flush();
        flushStream(backgroundStream_, true);
    });
    return true;
}

void VulkanCompute::shutdown() {
    if (!context_) return;
    background_ = false;
    flush();
    flushStream(backgroundStream_, true);
    context_->frames().removeFrameEndHook(frameHook_);
    if (backgroundStream_.lastTicket) queueOf(*context_, true).wait(backgroundStream_.lastTicket);
    if (graphicsStream_.lastTicket) context_->queue().wait(graphicsStream_.lastTicket);
    for (ComputeBuffer* b : owner_->buffers) b->release();
    for (ComputePipeline* p : owner_->pipelines) p->release();
    for (ComputeReadback* r : owner_->readbacks) r->release();
    owner_->drainDeferred();
    owner_->buffers.clear();
    owner_->pipelines.clear();
    owner_->readbacks.clear();
    if (owner_->spanPool != VK_NULL_HANDLE) vkDestroyQueryPool(context_->device(), owner_->spanPool, nullptr);
    owner_->spanPool = VK_NULL_HANDLE;
    owner_->context = nullptr;
    owner_.reset();
    graphicsStream_.paramRing.reset();
    backgroundStream_.paramRing.reset();
    if (readback_ != VK_NULL_HANDLE) context_->destroyBuffer(readback_, readbackAlloc_);
    readback_ = VK_NULL_HANDLE;
    readbackSize_ = 0;
    if (timePool_ != VK_NULL_HANDLE) vkDestroyQueryPool(context_->device(), timePool_, nullptr);
    timePool_ = VK_NULL_HANDLE;
    if (backgroundPool_ != VK_NULL_HANDLE) vkDestroyQueryPool(context_->device(), backgroundPool_, nullptr);
    backgroundPool_ = VK_NULL_HANDLE;
    backgroundStamps_.clear();
    timing_ = false;
    timed_.clear();
    context_ = nullptr;
}

bool VulkanCompute::available() const {
    if (!context_) return false;
    const VulkanComputeFeatures& f = context_->computeFeatures();
    return f.bufferDeviceAddress && f.shaderInt64;
}

std::shared_ptr<ComputeBuffer> VulkanCompute::createBuffer(VkDeviceSize size, std::string* error) {
    if (!available()) {
        fail(error, "the GPU device cannot reach buffers by address");
        return nullptr;
    }
    if (!background_ && owner_->deferredBytes >= kDeferredReclaimBytes) reclaim();
    if (size > ~VkDeviceSize{0} - kBufferGranule) {
        fail(error, "could not allocate a GPU buffer of that size");
        return nullptr;
    }
    const VkDeviceSize capacity = std::max(kBufferGranule, (size + kBufferGranule - 1) / kBufferGranule * kBufferGranule);
    std::shared_ptr<ComputeBuffer> b(new ComputeBuffer());
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    void* mapped = nullptr;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    const bool shared = async();
    if (!context_->createBuffer(capacity, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, b->buffer_, memory, offset,
                                b->allocId_, mapped, shared)) {
        if (!background_ && owner_->deferredBytes > 0) {
            reclaim();
        }
        if (b->buffer_ == VK_NULL_HANDLE &&
            !context_->createBuffer(capacity, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, b->buffer_, memory, offset,
                                    b->allocId_, mapped, shared)) {
            fail(error, "could not allocate a " + std::to_string(capacity) + "-byte GPU buffer");
            return nullptr;
        }
    }
    b->owner_ = owner_;
    b->address_ = context_->bufferAddress(b->buffer_);
    b->size_ = size;
    b->capacity_ = capacity;
    owner_->buffers.insert(b.get());

    // It reads zero until written.
    const ComputeAccess fill{b->address_, capacity, true};
    if (VkCommandBuffer cmd = commands({&fill, 1}); cmd != VK_NULL_HANDLE) {
        vkCmdFillBuffer(cmd, b->buffer_, 0, VK_WHOLE_SIZE, 0);
    }
    return b;
}

ComputePipelineBuild::~ComputePipelineBuild() {
    // Never adopted: no submission used it.
    if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
    if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, layout, nullptr);
}

ComputePipelineBuild::ComputePipelineBuild(ComputePipelineBuild&& o) noexcept
    : device(o.device), layout(o.layout), pipeline(o.pipeline), pushBytes(o.pushBytes), label(std::move(o.label)),
      error(std::move(o.error)) {
    o.layout = VK_NULL_HANDLE;
    o.pipeline = VK_NULL_HANDLE;
}

ComputePipelineBuild& ComputePipelineBuild::operator=(ComputePipelineBuild&& o) noexcept {
    if (this != &o) {
        this->~ComputePipelineBuild();
        new (this) ComputePipelineBuild(std::move(o));
    }
    return *this;
}

std::shared_ptr<ComputePipeline> VulkanCompute::createPipeline(const ComputePipelineDesc& desc, std::string* error) {
    return adoptPipeline(buildPipeline(desc), error);
}

std::shared_ptr<ComputePipeline> VulkanCompute::adoptPipeline(ComputePipelineBuild&& build, std::string* error) {
    if (build.pipeline == VK_NULL_HANDLE) {
        fail(error, build.error.empty() ? "no pipeline" : build.error);
        return nullptr;
    }
    std::shared_ptr<ComputePipeline> p(new ComputePipeline());
    p->pushBytes_ = build.pushBytes;
    p->layout_ = build.layout;
    p->pipeline_ = build.pipeline;
    build.layout = VK_NULL_HANDLE;
    build.pipeline = VK_NULL_HANDLE;
    p->owner_ = owner_;
    p->label_ = std::make_shared<const std::string>(std::move(build.label));
    owner_->pipelines.insert(p.get());
    return p;
}

ComputePipelineBuild VulkanCompute::buildPipeline(const ComputePipelineDesc& desc) const {
    ComputePipelineBuild b;
    if (!available()) {
        b.error = "the GPU device cannot reach buffers by address";
        return b;
    }
    if (desc.spirv.empty()) {
        b.error = "no SPIR-V";
        return b;
    }
    const VkDevice dev = context_->device();
    b.device = dev;
    const VkPhysicalDeviceLimits& limits = context_->deviceProperties().limits;
    if (desc.pushConstantBytes > limits.maxPushConstantsSize) {
        b.error = "push constants take " + std::to_string(desc.pushConstantBytes) + " bytes; the device allows " +
                  std::to_string(limits.maxPushConstantsSize);
        return b;
    }
    const uint64_t threads = uint64_t{desc.localSize[0]} * desc.localSize[1] * desc.localSize[2];
    if (threads == 0 || threads > limits.maxComputeWorkGroupInvocations ||
        desc.localSize[0] > limits.maxComputeWorkGroupSize[0] || desc.localSize[1] > limits.maxComputeWorkGroupSize[1] ||
        desc.localSize[2] > limits.maxComputeWorkGroupSize[2]) {
        b.error = "workgroup size " + std::to_string(desc.localSize[0]) + "x" + std::to_string(desc.localSize[1]) +
                  "x" + std::to_string(desc.localSize[2]) + " exceeds the device limits";
        return b;
    }

    VkShaderModuleCreateInfo smi{};
    smi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smi.codeSize = desc.spirv.size() * sizeof(uint32_t);
    smi.pCode = desc.spirv.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &smi, nullptr, &module) != VK_SUCCESS) {
        b.error = "vkCreateShaderModule failed for '" + desc.entry + "'";
        return b;
    }

    b.pushBytes = desc.pushConstantBytes;
    b.label = desc.label.empty() ? desc.entry : desc.label;
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, desc.pushConstantBytes};
    VkPipelineLayoutCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    lci.pushConstantRangeCount = desc.pushConstantBytes ? 1u : 0u;
    lci.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(dev, &lci, nullptr, &b.layout) != VK_SUCCESS) {
        vkDestroyShaderModule(dev, module, nullptr);
        b.layout = VK_NULL_HANDLE;
        b.error = "vkCreatePipelineLayout failed for '" + desc.entry + "'";
        return b;
    }

    const VkSpecializationMapEntry entries[3] = {
        {0, 0, sizeof(uint32_t)}, {1, sizeof(uint32_t), sizeof(uint32_t)}, {2, 2 * sizeof(uint32_t), sizeof(uint32_t)}};
    VkSpecializationInfo spec{3, entries, sizeof(desc.localSize), desc.localSize};
    VkComputePipelineCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pci.flags = pipelineStatsFlags();
    pci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pci.stage.module = module;
    pci.stage.pName = desc.entry.c_str();
    pci.stage.pSpecializationInfo = desc.localSizeSpecConstants ? &spec : nullptr;
    pci.layout = b.layout;
    const VkResult res = vkCreateComputePipelines(dev, context_->pipelineCache(), 1, &pci, nullptr, &b.pipeline);
    vkDestroyShaderModule(dev, module, nullptr);
    if (res != VK_SUCCESS) {
        b.pipeline = VK_NULL_HANDLE;
        b.error = "vkCreateComputePipelines failed for '" + desc.entry + "' (" + std::to_string(res) + ")";
    } else {
        logPipelineStats(dev, b.pipeline, b.label);
    }
    return b;
}

VkCommandBuffer VulkanCompute::commands(std::span<const ComputeAccess> access) {
    Stream& s = current();
    if (s.open == VK_NULL_HANDLE) {
        context_->frames().ensureFrame();
        const bool bg = recordingBackground();
        s.open = bg && async() ? context_->frames().beginComputeCommands() : context_->frames().beginCommands();
        if (s.open == VK_NULL_HANDLE) return VK_NULL_HANDLE;
        // A background release is timed whole, from when its work starts
        // (after the graphics it waits for) to its end: what it takes of the
        // gap between frames. Its first buffer opens the stamp, its last
        // closes it (flushStream).
        const bool first = bg && s.sealed.empty();
        if (first) backgroundStamped_ = false;
        if (first && timestamps()) {
            if (backgroundPool_ == VK_NULL_HANDLE) {
                VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                info.queryType = VK_QUERY_TYPE_TIMESTAMP;
                info.queryCount = kBackgroundQueries;
                if (vkCreateQueryPool(context_->device(), &info, nullptr, &backgroundPool_) != VK_SUCCESS)
                    backgroundPool_ = VK_NULL_HANDLE;
            }
            if (backgroundPool_ != VK_NULL_HANDLE && backgroundStamps_.size() < kBackgroundQueries / 2) {
                backgroundStampQuery_ = backgroundQuery_;
                backgroundQuery_ = (backgroundQuery_ + 2) % kBackgroundQueries;
                vkCmdResetQueryPool(s.open, backgroundPool_, backgroundStampQuery_, 2);
                vkCmdWriteTimestamp(s.open, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, backgroundPool_, backgroundStampQuery_);
                backgroundStamped_ = true;
            }
        }
        // After whatever was submitted before: draws reading a buffer this
        // work writes, and earlier writes it reads. (On the background
        // stream, after its own earlier work; the graphics queue's is
        // ordered by the semaphore its submission waits on.)
        memoryBarrier(s.open, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, kComputeStages,
                      kComputeAccess);
        s.reads.clear();
        s.writes.clear();
    }
    // After the operations recorded before it that it conflicts with: a
    // read waits for the writes to its range (read after write), a write
    // for the reads and writes (write after read, write after write). One
    // barrier orders it after all of them; the rest run beside it.
    const auto overlaps = [](const std::vector<Range>& held, const Range& r) {
        for (const Range& h : held)
            if (h.begin < r.end && r.begin < h.end) return true;
        return false;
    };
    const auto rangeOf = [](const ComputeAccess& a) {
        return Range{a.address, a.bytes > ~0ull - a.address ? ~0ull : a.address + a.bytes};
    };
    bool wait = s.reads.size() + s.writes.size() + access.size() > kMaxTrackedRanges;
    for (size_t i = 0; i < access.size() && !wait; ++i) {
        if (access[i].bytes == 0) continue;
        const Range r = rangeOf(access[i]);
        wait = overlaps(s.writes, r) || (access[i].write && overlaps(s.reads, r));
    }
    if (wait) barrier(s);
    for (const ComputeAccess& a : access)
        if (a.bytes != 0) (a.write ? s.writes : s.reads).push_back(rangeOf(a));
    return s.open;
}

void VulkanCompute::barrier(Stream& s) {
    if (s.open == VK_NULL_HANDLE) return;
    memoryBarrier(s.open, kComputeStages, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, kComputeStages,
                  kComputeAccess);
    s.reads.clear();
    s.writes.clear();
}

bool VulkanCompute::async() const { return context_ && context_->asyncComputeQueue() != nullptr; }

VulkanQueue& VulkanCompute::queueFor(bool isBackground) const { return queueOf(*context_, isBackground); }

void VulkanCompute::beginBackground() {
    if (!context_ || background_) return;
    background_ = true;
}

uint64_t VulkanCompute::endBackground() {
    if (!context_ || !background_) return 0;
    const uint64_t ticket = markBackground();
    background_ = false;
    return ticket;
}

uint64_t VulkanCompute::markBackground() {
    if (!backgroundStream_.holds()) return owner_->backgroundMarked;
    return ++owner_->backgroundMarked;
}

bool VulkanCompute::backgroundComplete(uint64_t ticket) const {
    if (!context_) return false;
    return owner_->backgroundSerialComplete(ticket);
}

void VulkanCompute::releaseBackground() {
    if (context_) flushStream(backgroundStream_, true);
}

void VulkanCompute::finishBackground() {
    if (!context_) return;
    flushStream(backgroundStream_, true);
    if (backgroundStream_.lastTicket) queueFor(true).wait(backgroundStream_.lastTicket);
}

double VulkanCompute::takeBackgroundMs() {
    if (context_) collectBackgroundStamps();
    return std::exchange(backgroundMs_, 0.0);
}

double VulkanCompute::lastBackgroundMs() {
    if (context_) collectBackgroundStamps();
    return lastBackgroundMs_;
}

void VulkanCompute::collectBackgroundStamps() {
    while (!backgroundStamps_.empty() && queueFor(true).isComplete(backgroundStamps_.front().ticket)) {
        uint64_t stamps[2] = {0, 0};
        if (vkGetQueryPoolResults(context_->device(), backgroundPool_, backgroundStamps_.front().query, 2,
                                  sizeof(stamps), stamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            lastBackgroundMs_ =
                static_cast<double>((stamps[1] - stamps[0]) & owner_->timestampMask) * owner_->timestampNs * 1e-6;
            backgroundMs_ += lastBackgroundMs_;
        }
        backgroundStamps_.pop_front();
    }
}

void VulkanCompute::acquireBackground(uint64_t serial) {
    if (!context_) return;
    // Wanted before the frame's end released it: it goes now.
    if (serial > owner_->backgroundSubmitted) flushStream(backgroundStream_, true);
    // On one queue, submission order is all the graphics work after it needs.
    if (!async()) return;
    const uint64_t ticket = owner_->backgroundTicket(serial);
    if (!ticket || ticket <= acquire_) return;
    acquire_ = ticket;
    // A graphics submission to carry the wait, at the latest when the frame
    // ends, before anything that reads the work (consumers flush() first).
    commands({});
}

bool VulkanCompute::write(ComputeBuffer& buffer, VkDeviceSize offset, const void* data, VkDeviceSize size) {
    if (!context_ || buffer.buffer_ == VK_NULL_HANDLE || offset > buffer.size_ || size > buffer.size_ - offset) return false;
    if (size == 0) return true;
    UploadSlice slice = context_->frames().allocUpload(size, 4);
    if (!slice) return false;
    std::memcpy(slice.mapped, data, static_cast<size_t>(size));
    const ComputeAccess to{buffer.address_ + offset, size, true};
    VkCommandBuffer cmd = commands({&to, 1});
    if (cmd == VK_NULL_HANDLE) return false;
    copyBufferChunked(cmd, slice.buffer, slice.offset, buffer.buffer_, offset, size);
    return true;
}

bool VulkanCompute::write(ComputeBuffer& buffer, VkDeviceSize offset, VkDeviceSize size,
                          const std::function<void(uint8_t*)>& fill) {
    if (!context_ || buffer.buffer_ == VK_NULL_HANDLE || offset > buffer.size_ || size > buffer.size_ - offset) return false;
    if (size == 0) return true;
    UploadSlice slice = context_->frames().allocUpload(size, 4);
    if (!slice) return false;
    fill(static_cast<uint8_t*>(slice.mapped));
    const ComputeAccess to{buffer.address_ + offset, size, true};
    VkCommandBuffer cmd = commands({&to, 1});
    if (cmd == VK_NULL_HANDLE) return false;
    copyBufferChunked(cmd, slice.buffer, slice.offset, buffer.buffer_, offset, size);
    return true;
}

bool VulkanCompute::uploadSpilledParams(std::span<const uint8_t> params, uint64_t& outAddress, ComputeAccess& outRead) {
    if (!context_ || params.empty()) return false;
    Stream& s = current();
    const VkDeviceSize padded = std::max<VkDeviceSize>(16, (params.size() + 15) & ~VkDeviceSize(15));
    const VkDeviceSize wantCap = std::max<VkDeviceSize>(65536, padded * 2);
    if (!s.paramRing || s.paramRing->size() < wantCap) {
        std::string unused;
        s.paramRing = createBuffer(wantCap, &unused);
        s.paramOffset = 0;
        if (!s.paramRing) return false;
    }
    VkDeviceSize off = (s.paramOffset + 15) & ~VkDeviceSize(15);
    if (off + padded > s.paramRing->size()) off = 0;
    if (!write(*s.paramRing, off, params.data(), params.size())) return false;
    s.paramOffset = off + padded;
    outAddress = s.paramRing->address() + off;
    outRead = ComputeAccess{outAddress, params.size(), false};
    return true;
}

bool VulkanCompute::dispatch(const ComputePipeline& pipeline, std::span<const uint8_t> push, const uint32_t groups[3],
                             std::span<const ComputeAccess> access) {
    return dispatch(pipeline, push, groups, nullptr, 0, access);
}

bool VulkanCompute::dispatchCounted(const ComputePipeline& pipeline, std::span<const uint8_t> push,
                                    const ComputeBuffer& counts, VkDeviceSize offset,
                                    std::span<const ComputeAccess> access) {
    if (counts.buffer() == VK_NULL_HANDLE || offset % 4 != 0 || offset + 12 > counts.size()) return false;
    const uint32_t some[3] = {1, 1, 1};
    return dispatch(pipeline, push, some, &counts, offset, access);
}

bool VulkanCompute::dispatch(const ComputePipeline& pipeline, std::span<const uint8_t> push, const uint32_t groups[3],
                             const ComputeBuffer* counts, VkDeviceSize countsOffset,
                             std::span<const ComputeAccess> access) {
    if (!context_ || pipeline.pipeline_ == VK_NULL_HANDLE || push.size() != pipeline.pushBytes_) return false;
    if (groups[0] == 0 || groups[1] == 0 || groups[2] == 0) return true;
    VkCommandBuffer cmd = commands(access);
    if (cmd == VK_NULL_HANDLE) return false;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline_);
    if (!push.empty()) {
        vkCmdPushConstants(cmd, pipeline.layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, static_cast<uint32_t>(push.size()),
                           push.data());
    }
    // A pair of queries the ring still has free (none: this one goes untimed).
    const bool timed = timing_ && timePool_ != VK_NULL_HANDLE && timed_.size() < kTimedQueries / 2;
    const uint32_t query = nextQuery_;
    if (timed) {
        nextQuery_ = (nextQuery_ + 2) % kTimedQueries;
        vkCmdResetQueryPool(cmd, timePool_, query, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timePool_, query);
    }
    if (counts) {
        vkCmdDispatchIndirect(cmd, counts->buffer(), countsOffset);
    } else {
        vkCmdDispatch(cmd, groups[0], groups[1], groups[2]);
    }
    if (timed) {
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timePool_, query + 1);
        timed_.push_back({pipeline.label_, query, 0, recordingBackground()});
    }
    Stream& s = current();
    if (recordingBackground()) {
        // Held to the frame's release: sealed, after a barrier the next
        // buffer's work waits behind, and the next dispatch opens another.
        if (++s.openDispatches >= kMaxDispatchesPerSubmit) {
            memoryBarrier(s.open, kComputeStages, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
            s.sealed.push_back(s.open);
            s.open = VK_NULL_HANDLE;
            s.reads.clear();
            s.writes.clear();
            s.openDispatches = 0;
        }
        return true;
    }
    if (++s.openDispatches >= kMaxDispatchesPerSubmit) {
        const uint64_t prev = s.prevBatchTicket;
        const uint64_t ticket = flush();
        if (!ticket) return false;
        if (prev > 0 && !queueFor(false).wait(prev)) return false;
        s.prevBatchTicket = ticket;
    }
    return true;
}

bool VulkanCompute::timestamps() {
    if (!context_) return false;
    if (owner_->timestampNs == 0.0) {
        owner_->timestampNs = -1.0;
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(context_->physicalDevice(), &props);
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(context_->physicalDevice(), &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(context_->physicalDevice(), &familyCount, families.data());
        // The graphics family's, and the async compute family's where the
        // background stream runs: both must stamp, at the fewer bits.
        auto bitsOf = [&](int family) {
            return family >= 0 && static_cast<uint32_t>(family) < familyCount ? families[family].timestampValidBits : 0u;
        };
        uint32_t bits = bitsOf(context_->queueFamilies().graphicsFamily);
        if (async()) bits = std::min(bits, bitsOf(context_->queueFamilies().computeFamily));
        if (bits != 0 && props.limits.timestampPeriod > 0.0f) {
            owner_->timestampMask = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
            owner_->timestampNs = props.limits.timestampPeriod;
        }
    }
    return owner_->timestampNs > 0.0;
}

std::shared_ptr<ComputeSpan> VulkanCompute::beginSpan() {
    if (!timestamps()) return nullptr;
    if (owner_->spanPool == VK_NULL_HANDLE) {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = kSpanQueries;
        if (vkCreateQueryPool(context_->device(), &info, nullptr, &owner_->spanPool) != VK_SUCCESS) {
            owner_->spanPool = VK_NULL_HANDLE;
            owner_->timestampNs = -1.0;
            return nullptr;
        }
        for (uint32_t q = kSpanQueries; q >= 2; q -= 2) owner_->freeSpans.push_back(q - 2);
    }
    if (owner_->freeSpans.empty()) return nullptr;
    std::shared_ptr<ComputeSpan> span(new ComputeSpan());
    span->owner_ = owner_;
    span->query_ = owner_->freeSpans.back();
    span->background_ = recordingBackground();
    span->frame_ = context_->frames().frameSerial();
    owner_->freeSpans.pop_back();
    VkCommandBuffer cmd = commands({});
    if (cmd == VK_NULL_HANDLE) {
        owner_->freeSpans.push_back(span->query_);
        span->owner_.reset();
        return nullptr;
    }
    vkCmdResetQueryPool(cmd, owner_->spanPool, span->query_, 2);
    // At the bottom: once everything before it is done, so the span holds
    // only its own work.
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, owner_->spanPool, span->query_);
    return span;
}

void VulkanCompute::endSpan(ComputeSpan& span) {
    if (!context_ || span.owner_ != owner_ || span.ticket_) return;
    VkCommandBuffer cmd = commands({});
    if (cmd == VK_NULL_HANDLE) return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, owner_->spanPool, span.query_ + 1);
    span.crossed_ = context_->frames().frameSerial() != span.frame_;
    span.ticket_ = span.background_ ? markBackground() : flush();
}

void VulkanCompute::setTiming(bool on) {
    if (on && timePool_ == VK_NULL_HANDLE && context_) {
        if (!timestamps()) return;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = kTimedQueries;
        if (vkCreateQueryPool(context_->device(), &info, nullptr, &timePool_) != VK_SUCCESS) {
            timePool_ = VK_NULL_HANDLE;
            return;
        }
    }
    timing_ = on && timePool_ != VK_NULL_HANDLE;
}

void VulkanCompute::collectTimes() {
    while (!timed_.empty() && timed_.front().ticket && queueFor(timed_.front().background).isComplete(timed_.front().ticket)) {
        const TimedDispatch& t = timed_.front();
        uint64_t stamps[2] = {0, 0};
        if (vkGetQueryPoolResults(context_->device(), timePool_, t.query, 2, sizeof(stamps), stamps, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            const double ms =
                static_cast<double>((stamps[1] - stamps[0]) & owner_->timestampMask) * owner_->timestampNs * 1e-6;
            auto it = std::find_if(times_.begin(), times_.end(), [&](const ComputeTime& c) {
                return c.label == *t.label && c.background == t.background;
            });
            if (it == times_.end()) it = times_.insert(times_.end(), ComputeTime{*t.label, 0.0, 0, t.background});
            it->ms += ms;
            ++it->dispatches;
        }
        timed_.pop_front();
    }
}

std::vector<ComputeTime> VulkanCompute::takeTimes() {
    if (context_) collectTimes();
    return std::exchange(times_, {});
}

bool VulkanCompute::read(const ComputeBuffer& buffer, VkDeviceSize offset, void* out, VkDeviceSize size) {
    if (!context_ || buffer.buffer_ == VK_NULL_HANDLE || offset > buffer.size_ || size > buffer.size_ - offset) return false;
    if (size == 0) return true;
    if (size > readbackSize_) {
        if (readback_ != VK_NULL_HANDLE) context_->destroyBuffer(readback_, readbackAlloc_);
        readback_ = VK_NULL_HANDLE;
        readbackSize_ = 0;
        // Cached host memory where there is some: the CPU reads it back.
        VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (findMemoryType(context_->memoryProperties(), ~0u, props | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            props |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        }
        const VkDeviceSize grown = std::max(size, VkDeviceSize{64 * 1024});
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize memOffset = 0;
        if (!context_->createBuffer(grown, VK_BUFFER_USAGE_TRANSFER_DST_BIT, props, readback_, memory, memOffset,
                                    readbackAlloc_, readbackMapped_, async())) {
            LOG_ERROR("VulkanCompute: could not allocate a %zu-byte readback buffer", static_cast<size_t>(grown));
            return false;
        }
        readbackSize_ = grown;
    }
    const ComputeAccess from{buffer.address_ + offset, size, false};
    VkCommandBuffer cmd = commands({&from, 1});
    if (cmd == VK_NULL_HANDLE) return false;
    copyBufferChunked(cmd, buffer.buffer_, offset, readback_, 0, size);
    memoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                  VK_ACCESS_HOST_READ_BIT);
    const bool bg = recordingBackground();
    const uint64_t ticket = bg ? flushStream(backgroundStream_, true) : flush();
    if (!ticket || !queueFor(bg).wait(ticket)) return false;
    std::memcpy(out, readbackMapped_, static_cast<size_t>(size));
    if (!bg) {
        graphicsStream_.prevBatchTicket = 0;
        if (!backgroundStream_.holds() && !owner_->deferred.empty()) {
            const uint64_t gfxLast = context_->queue().lastSubmittedTicket();
            VulkanQueue* aq = context_->asyncComputeQueue();
            if ((!gfxLast || context_->queue().isComplete(gfxLast)) &&
                (!aq || !aq->lastSubmittedTicket() || aq->isComplete(aq->lastSubmittedTicket()))) {
                owner_->drainDeferred();
            }
        }
    }
    return true;
}

std::shared_ptr<ComputeReadback> VulkanCompute::readLater(const ComputeBuffer& buffer, VkDeviceSize offset,
                                                          VkDeviceSize size) {
    if (!context_ || buffer.buffer_ == VK_NULL_HANDLE || offset > buffer.size_ || size > buffer.size_ - offset ||
        size == 0)
        return nullptr;
    if (!background_ && owner_->deferredBytes >= kDeferredReclaimBytes) reclaim();
    std::shared_ptr<ComputeReadback> r(new ComputeReadback());
    r->owner_ = owner_;
    VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (findMemoryType(context_->memoryProperties(), ~0u, props | VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
        props |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize memOffset = 0;
    const bool shared = async();
    if (!context_->createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, props, r->buffer_, memory, memOffset,
                                r->allocId_, r->mapped_, shared)) {
        if (!background_ && owner_->deferredBytes > 0) reclaim();
        if (r->buffer_ == VK_NULL_HANDLE &&
            !context_->createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, props, r->buffer_, memory, memOffset,
                                    r->allocId_, r->mapped_, shared)) {
            LOG_ERROR("VulkanCompute: could not allocate a %zu-byte readback buffer", static_cast<size_t>(size));
            return nullptr;
        }
    }
    r->size_ = size;
    owner_->readbacks.insert(r.get());
    const ComputeAccess from{buffer.address_ + offset, size, false};
    VkCommandBuffer cmd = commands({&from, 1});
    if (cmd == VK_NULL_HANDLE) return nullptr;
    copyBufferChunked(cmd, buffer.buffer_, offset, r->buffer_, 0, size);
    memoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                  VK_ACCESS_HOST_READ_BIT);
    r->background_ = recordingBackground();
    r->ticket_ = r->background_ ? markBackground() : flush();
    if (!r->ticket_) return nullptr;
    return r;
}

bool VulkanCompute::recordGraphics(const std::function<void(VkCommandBuffer)>& fn) {
    if (!context_ || background_ || !fn) return false;
    // What it touches is not known: after everything, before everything.
    VkCommandBuffer cmd = commands(kAnyAccess);
    if (cmd == VK_NULL_HANDLE) return false;
    fn(cmd);
    return true;
}

uint64_t VulkanCompute::flush() { return flushStream(graphicsStream_, false); }

void VulkanCompute::reclaim() {
    if (!context_ || !owner_ || background_) return;
    if (backgroundStream_.holds()) return;
    flush();
    graphicsStream_.prevBatchTicket = 0;
    if (owner_->deferred.empty()) return;
    context_->queue().waitIdle();
    if (VulkanQueue* asyncQueue = context_->asyncComputeQueue()) asyncQueue->waitIdle();
    owner_->drainDeferred();
}

uint64_t VulkanCompute::flushStream(Stream& s, bool isBackground) {
    if (!context_ || !s.holds()) return s.lastTicket;
    // Everything submitted after this sees what the work wrote.
    if (s.open != VK_NULL_HANDLE) {
        memoryBarrier(s.open, kComputeStages, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        s.sealed.push_back(s.open);
    }
    std::vector<VkCommandBuffer> cmds = std::move(s.sealed);
    s.sealed.clear();
    s.open = VK_NULL_HANDLE;
    s.reads.clear();
    s.writes.clear();
    s.openDispatches = 0;
    s.paramOffset = 0;
    std::vector<SemaphoreWait> waits;
    uint64_t ticket = 0;
    if (isBackground) {
        // After the graphics queue's work so far: the writes it reads (this
        // stream's graphics work recorded before it included), and frames
        // still drawing from what it rewrites.
        // Without an async queue it goes to the graphics queue, after
        // everything there in submission order.
        flush();
        if (async()) {
            if (const uint64_t g = context_->queue().lastSubmittedTicket())
                waits.push_back({context_->queue().timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g});
        }
        const bool stamped = backgroundStamped_;
        if (stamped) vkCmdWriteTimestamp(cmds.back(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, backgroundPool_,
                                         backgroundStampQuery_ + 1);
        backgroundStamped_ = false;
        // One submission a buffer, in order on the queue: the first waits
        // for the graphics, the rest come after it. A failed one drops the
        // rest (they would run on what it did not write; the frame slot's
        // pool reset takes them back).
        for (size_t i = 0; i < cmds.size(); i++) {
            if (i > 0 && !ticket) break;
            ticket = async() ? context_->frames().submitCompute(cmds[i], i == 0 ? std::move(waits) : std::vector<SemaphoreWait>{})
                             : context_->frames().submit(cmds[i], i == 0 ? std::move(waits) : std::vector<SemaphoreWait>{});
        }
        if (stamped && ticket) backgroundStamps_.push_back({backgroundStampQuery_, ticket});
        // The serials handed out so far are this submission's (a failed
        // one's complete at once: there is nothing to wait for).
        if (owner_->backgroundMarked > owner_->backgroundSubmitted) {
            owner_->backgroundSubmits.push_back({owner_->backgroundMarked, ticket});
            owner_->backgroundSubmitted = owner_->backgroundMarked;
        }
    } else {
        if (acquire_ > acquired_) {
            waits.push_back({queueFor(true).timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, acquire_});
            acquired_ = acquire_;
        }
        // The graphics stream submits as it goes (dispatch): one buffer.
        ticket = context_->frames().submit(cmds.front(), std::move(waits));
    }
    if (ticket) s.lastTicket = ticket;
    // The dispatches timed in it finish with it (a failed submission's never).
    for (TimedDispatch& t : timed_)
        if (t.ticket == 0 && t.background == isBackground) t.ticket = ticket;
    if (!ticket)
        std::erase_if(timed_, [&](const TimedDispatch& t) { return t.ticket == 0 && t.background == isBackground; });
    if (!timed_.empty()) collectTimes();
    return ticket;
}

} // namespace bro::render
