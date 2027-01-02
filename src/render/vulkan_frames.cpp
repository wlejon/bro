#include "render/vulkan_frames.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>

namespace bro::render {

namespace {

constexpr VkDeviceSize kUploadChunkSize = 4ull * 1024 * 1024;
constexpr uint32_t kDescriptorSetsPerPool = 256;

thread_local uint32_t t_lane = 0;

VkDeviceSize alignUp(VkDeviceSize v, VkDeviceSize a) {
    return (v + a - 1) / a * a;
}

} // namespace

void VulkanFrames::setLane(uint32_t lane) { t_lane = lane; }
uint32_t VulkanFrames::lane() { return t_lane; }

VulkanFrames::~VulkanFrames() {
    shutdown();
}

bool VulkanFrames::init(VulkanContext& context) {
    context_ = &context;
    const auto& limits = context.deviceProperties().limits;
    minUploadAlignment_ = std::max<VkDeviceSize>({16, limits.minUniformBufferOffsetAlignment,
                                                  limits.minStorageBufferOffsetAlignment,
                                                  limits.optimalBufferCopyOffsetAlignment,
                                                  limits.nonCoherentAtomSize});

    for (auto& slot : slots_) {
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = static_cast<uint32_t>(context.queueFamilies().graphicsFamily);
        if (vkCreateCommandPool(context.device(), &poolInfo, nullptr, &slot.arenas[0].commandPool) != VK_SUCCESS) {
            LOG_ERROR("VulkanFrames: failed to create a frame command pool");
            return false;
        }
        if (context.asyncComputeQueue()) {
            poolInfo.queueFamilyIndex = static_cast<uint32_t>(context.queueFamilies().computeFamily);
            if (vkCreateCommandPool(context.device(), &poolInfo, nullptr, &slot.computePool) != VK_SUCCESS) {
                LOG_ERROR("VulkanFrames: failed to create a frame compute command pool");
                return false;
            }
        }
    }
    return true;
}

void VulkanFrames::shutdown() {
    if (!context_) return;
    VkDevice device = context_->device();
    if (VulkanQueue* compute = context_->asyncComputeQueue()) {
        compute->waitIdle();
        compute->drain();
    }
    queue().waitIdle();
    queue().drain();
    frameEndHooks_.clear();
    {
        auto local = std::move(pending_);
        pending_.clear();
        for (auto& fn : local) fn();
        pending_.clear();
    }
    releaseRetired(true);
    for (auto& [pool, buffers] : spareComputePools_) vkDestroyCommandPool(device, pool, nullptr);
    spareComputePools_.clear();
    for (auto& slot : slots_) {
        auto deferred = std::move(slot.deferred);
        slot.deferred.clear();
        for (auto& fn : deferred) fn();
        for (Arena& arena : slot.arenas) {
            for (auto& chunk : arena.uploads) destroyUploadChunk(chunk);
            for (VkDescriptorPool pool : arena.descriptorPools) vkDestroyDescriptorPool(device, pool, nullptr);
            if (arena.commandPool != VK_NULL_HANDLE) vkDestroyCommandPool(device, arena.commandPool, nullptr);
            arena = Arena{};
        }
        if (slot.computePool != VK_NULL_HANDLE) vkDestroyCommandPool(device, slot.computePool, nullptr);
        slot.computePool = VK_NULL_HANDLE;
        slot.computeBuffers.clear();
    }
    context_ = nullptr;
}

VulkanQueue& VulkanFrames::queue() {
    return context_->queue();
}

void VulkanFrames::beginFrame() {
    if (serial_ > 0) {
        // Hooks submit work still open in the closing frame. Iterate a copy: a
        // hook may remove itself (or another) while running.
        auto hooks = frameEndHooks_;
        auto isLive = [&](HookId id) {
            for (const auto& [hid, _] : frameEndHooks_)
                if (hid == id) return true;
            return false;
        };
        for (auto& [id, hook] : hooks) {
            if (isLive(id)) hook();
        }
        Slot& closing = slots_[frameIndex()];
        if (!closing.used && pending_.empty() && !queue().isComplete(slots_[(serial_ + 1) % kFramesInFlight].ticket))
            return;
        if (closing.openCommandBuffers > 0) {
            LOG_ERROR("VulkanFrames: frame %llu ended with %u command buffer(s) never submitted",
                      static_cast<unsigned long long>(serial_), closing.openCommandBuffers.load());
        }
        // Sealed, not lazy: the next submission is the next frame's work, and
        // waiting on that when this slot comes round again would hold the CPU
        // for the GPU time of the frame after this one.
        closing.ticket = queue().sealTicket();
        if (VulkanQueue* compute = context_->asyncComputeQueue()) closing.computeTicket = compute->lastSubmittedTicket();
        for (auto& fn : pending_) closing.deferred.push_back(std::move(fn));
        pending_.clear();
    }
    ++serial_;
    recycle(slots_[frameIndex()]);
}

void VulkanFrames::recycle(Slot& slot) {
    queue().wait(slot.ticket);
    // Done is not submitted: the driver can signal the timeline while the
    // queue thread is still in the vkQueueSubmit that carried it, and a pool
    // is externally synchronized with every call using its buffers. Reset
    // under that call, the validation layer's record of the submission went
    // with the pool, and its next frame's layouts were checked against the
    // state from the one before (Lavapipe, under load).
    queue().waitSubmitted(slot.ticket);
    if (VulkanQueue* compute = context_->asyncComputeQueue(); compute && slot.computeTicket)
        compute->waitSubmitted(slot.computeTicket);
    // A frame's graphics waits for the compute it reads, so this is done by
    // now unless the compute's results are not read yet (a background job
    // still running): then what it may still use is retired, not waited for.
    releaseRetired(false);
    // A slot that recorded no compute keeps its arenas (that work cannot be
    // reading them); its deferred destructors wait all the same, as what they
    // release may be the job's.
    VulkanQueue* compute = context_->asyncComputeQueue();
    if (compute && slot.computeTicket && !compute->isComplete(slot.computeTicket)) {
        if (slot.computeUsed) {
            retire(slot);
            return;
        }
        Retired r;
        r.computeTicket = slot.computeTicket;
        r.deferred = std::move(slot.deferred);
        retired_.push_back(std::move(r));
    }
    for (auto& fn : slot.deferred) fn();
    slot.deferred.clear();
    slot.computeUsed = false;

    VkDevice device = context_->device();
    for (Arena& arena : slot.arenas) {
        if (arena.commandPool != VK_NULL_HANDLE) vkResetCommandPool(device, arena.commandPool, 0);
        arena.nextCommandBuffer = 0;
    }
    if (slot.computePool != VK_NULL_HANDLE) vkResetCommandPool(device, slot.computePool, 0);
    slot.nextComputeBuffer = 0;
    slot.openCommandBuffers = 0;
    slot.used = false;

    // A frame that needed more than one upload chunk gets one chunk big
    // enough for all of it next time (up to 4 chunks), so the arena settles
    // at one buffer without pinning a huge transient burst forever.
    for (Arena& arena : slot.arenas) {
        auto& uploads = arena.uploads;
        if (uploads.size() > 1 || (uploads.size() == 1 && uploads[0].size > kUploadChunkSize * 4)) {
            VkDeviceSize total = 0;
            for (auto& chunk : uploads) {
                total += chunk.size;
                destroyUploadChunk(chunk);
            }
            uploads.clear();
            addUploadChunk(arena, std::min(total, kUploadChunkSize * 4));
        }
        for (auto& chunk : uploads) {
            // (An address or an index that a frame read here and never wrote is then told by the look of it.)
            if (trackAddresses() && chunk.mapped) std::memset(chunk.mapped, 0xDB, static_cast<size_t>(chunk.used));
            chunk.used = 0;
        }

        for (VkDescriptorPool pool : arena.descriptorPools) vkResetDescriptorPool(device, pool, 0);
        arena.activeDescriptorPool = 0;
    }
}

void VulkanFrames::retire(Slot& slot) {
    VkDevice device = context_->device();
    Retired r;
    r.computeTicket = slot.computeTicket;
    r.computePool = slot.computePool;
    r.computeBuffers = std::move(slot.computeBuffers);
    r.deferred = std::move(slot.deferred);
    for (Arena& arena : slot.arenas) {
        r.uploads.insert(r.uploads.end(), arena.uploads.begin(), arena.uploads.end());
        r.descriptorPools.insert(r.descriptorPools.end(), arena.descriptorPools.begin(), arena.descriptorPools.end());
    }
    retired_.push_back(std::move(r));

    // The graphics half is done: its pool resets as ever. The rest is new
    // (the uploads and descriptor pools made as they are next wanted).
    for (Arena& arena : slot.arenas) {
        if (arena.commandPool != VK_NULL_HANDLE) vkResetCommandPool(device, arena.commandPool, 0);
        arena.nextCommandBuffer = 0;
        arena.uploads.clear();
        arena.descriptorPools.clear();
        arena.activeDescriptorPool = 0;
    }
    slot.computeBuffers.clear();
    slot.deferred.clear();
    slot.computePool = VK_NULL_HANDLE;
    if (!spareComputePools_.empty()) {
        slot.computePool = spareComputePools_.back().first;
        slot.computeBuffers = std::move(spareComputePools_.back().second);
        spareComputePools_.pop_back();
    } else {
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = static_cast<uint32_t>(context_->queueFamilies().computeFamily);
        if (vkCreateCommandPool(device, &poolInfo, nullptr, &slot.computePool) != VK_SUCCESS) {
            LOG_ERROR("VulkanFrames: failed to create a frame compute command pool");
            slot.computePool = VK_NULL_HANDLE;
        }
    }
    slot.nextComputeBuffer = 0;
    slot.computeTicket = 0;
    slot.computeUsed = false;
    slot.openCommandBuffers = 0;
    slot.used = false;
}

void VulkanFrames::releaseRetired(bool all) {
    if (retired_.empty()) return;
    VulkanQueue* compute = context_->asyncComputeQueue();
    VkDevice device = context_->device();
    size_t done = 0;
    for (; done < retired_.size(); ++done) {
        Retired& r = retired_[done];
        if (!all && compute && !compute->isComplete(r.computeTicket)) break;
        for (auto& fn : r.deferred) fn();
        for (auto& chunk : r.uploads) destroyUploadChunk(chunk);
        for (VkDescriptorPool pool : r.descriptorPools) vkDestroyDescriptorPool(device, pool, nullptr);
        if (r.computePool != VK_NULL_HANDLE) {
            if (compute && r.computeTicket) compute->waitSubmitted(r.computeTicket);   // (as recycle's)
            vkResetCommandPool(device, r.computePool, 0);
            spareComputePools_.emplace_back(r.computePool, std::move(r.computeBuffers));
        }
    }
    retired_.erase(retired_.begin(), retired_.begin() + static_cast<std::ptrdiff_t>(done));
}

VkCommandBuffer VulkanFrames::nextBuffer(VkCommandPool pool, std::vector<VkCommandBuffer>& buffers, size_t& next) {
    if (next == buffers.size()) {
        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = pool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(context_->device(), &allocInfo, &cmd) != VK_SUCCESS) {
            LOG_ERROR("VulkanFrames: failed to allocate a frame command buffer");
            return VK_NULL_HANDLE;
        }
        buffers.push_back(cmd);
    }
    VkCommandBuffer cmd = buffers[next];
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS) {
        LOG_ERROR("VulkanFrames: vkBeginCommandBuffer failed");
        return VK_NULL_HANDLE;
    }
    ++next;
    Slot& slot = slots_[frameIndex()];
    slot.used = true;
    ++slot.openCommandBuffers;
    return cmd;
}

VkCommandBuffer VulkanFrames::beginComputeCommands() {
    ensureFrame();
    Slot& slot = slots_[frameIndex()];
    if (slot.computePool == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    VkCommandBuffer cmd = nextBuffer(slot.computePool, slot.computeBuffers, slot.nextComputeBuffer);
    if (cmd != VK_NULL_HANDLE) slot.computeUsed = true;
    return cmd;
}

uint64_t VulkanFrames::submitCompute(VkCommandBuffer cmd, std::vector<SemaphoreWait> waits,
                                     std::vector<SemaphoreSignal> signals) {
    Slot& slot = slots_[frameIndex()];
    if (slot.openCommandBuffers > 0) --slot.openCommandBuffers;
    VulkanQueue* compute = context_->asyncComputeQueue();
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS || !compute) {
        LOG_ERROR("VulkanFrames: ending or submitting a compute command buffer failed");
        return 0;
    }
    QueueSubmit batch;
    batch.commandBuffers.push_back(cmd);
    batch.waits = std::move(waits);
    batch.signals = std::move(signals);
    return compute->submit(batch);
}

VkCommandBuffer VulkanFrames::beginCommands(uint32_t lane) {
    ensureFrame();
    Arena& arena = slots_[frameIndex()].arenas[lane];
    if (arena.commandPool == VK_NULL_HANDLE) {
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = static_cast<uint32_t>(context_->queueFamilies().graphicsFamily);
        if (vkCreateCommandPool(context_->device(), &poolInfo, nullptr, &arena.commandPool) != VK_SUCCESS) {
            LOG_ERROR("VulkanFrames: failed to create lane %u's command pool", lane);
            arena.commandPool = VK_NULL_HANDLE;
            return VK_NULL_HANDLE;
        }
    }
    return nextBuffer(arena.commandPool, arena.commandBuffers, arena.nextCommandBuffer);
}

uint64_t VulkanFrames::submit(VkCommandBuffer cmd, std::vector<SemaphoreWait> waits,
                              std::vector<SemaphoreSignal> signals) {
    return submit(std::vector<VkCommandBuffer>{cmd}, std::move(waits), std::move(signals));
}

uint64_t VulkanFrames::submit(const std::vector<VkCommandBuffer>& cmds, std::vector<SemaphoreWait> waits,
                              std::vector<SemaphoreSignal> signals) {
    Slot& slot = slots_[frameIndex()];
    bool ended = true;
    for (VkCommandBuffer cmd : cmds) {
        if (slot.openCommandBuffers > 0) --slot.openCommandBuffers;
        ended = vkEndCommandBuffer(cmd) == VK_SUCCESS && ended;
    }
    if (!ended) {
        LOG_ERROR("VulkanFrames: vkEndCommandBuffer failed");
        return 0;
    }
    QueueSubmit batch;
    batch.commandBuffers = cmds;
    batch.waits = std::move(waits);
    batch.signals = std::move(signals);
    return queue().submit(batch);
}

bool VulkanFrames::addUploadChunk(Arena& arena, VkDeviceSize minSize) {
    UploadChunk chunk;
    chunk.size = std::max(kUploadChunkSize, alignUp(minSize, kUploadChunkSize));
    const VkBufferUsageFlags usage =
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | context_->rayQueryInputUsage();
    // (Shared: async compute reads its parameters and uniforms from here too.)
    if (!context_->createBuffer(chunk.size, usage,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                chunk.buffer, chunk.memory, chunk.memoryOffset, chunk.allocId,
                                chunk.mapped, /*shared=*/true) || !chunk.mapped) {
        LOG_ERROR("VulkanFrames: failed to create a %llu-byte upload chunk",
                  static_cast<unsigned long long>(chunk.size));
        destroyUploadChunk(chunk);
        return false;
    }
    arena.uploads.push_back(chunk);
    return true;
}

void VulkanFrames::destroyUploadChunk(UploadChunk& chunk) {
    if (chunk.buffer != VK_NULL_HANDLE || chunk.allocId != 0)
        context_->destroyBuffer(chunk.buffer, chunk.allocId);
    chunk = UploadChunk{};
}

UploadSlice VulkanFrames::allocUpload(VkDeviceSize size, VkDeviceSize alignment) {
    ensureFrame();
    Slot& slot = slots_[frameIndex()];
    const VkDeviceSize align = std::max(alignment, minUploadAlignment_);
    Arena& arena = slot.arenas[lane()];
    UploadChunk* chunk = arena.uploads.empty() ? nullptr : &arena.uploads.back();
    if (!chunk || alignUp(chunk->used, align) + size > chunk->size) {
        if (!addUploadChunk(arena, size)) return {};
        chunk = &arena.uploads.back();
    }
    UploadSlice slice;
    slice.buffer = chunk->buffer;
    slice.offset = alignUp(chunk->used, align);
    slice.size = size;
    slice.mapped = static_cast<char*>(chunk->mapped) + slice.offset;
    chunk->used = slice.offset + size;
    slot.used = true;
    return slice;
}

VkDescriptorPool VulkanFrames::createDescriptorPool() {
    std::vector<VkDescriptorPoolSize> sizes = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kDescriptorSetsPerPool * 4},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kDescriptorSetsPerPool * 2},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kDescriptorSetsPerPool},
        // (The scene's custom sets hold six storage buffers and eight
        // samplers, its land sets bare images and a few samplers.)
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kDescriptorSetsPerPool * 4},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kDescriptorSetsPerPool * 12},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kDescriptorSetsPerPool * 6},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kDescriptorSetsPerPool / 2},
    };
    if (context_->hasRayQuery()) {
        sizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, kDescriptorSetsPerPool});
    }
    VkDescriptorPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.maxSets = kDescriptorSetsPerPool;
    info.poolSizeCount = static_cast<uint32_t>(sizes.size());
    info.pPoolSizes = sizes.data();
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(context_->device(), &info, nullptr, &pool) != VK_SUCCESS) {
        LOG_ERROR("VulkanFrames: failed to create a frame descriptor pool");
        return VK_NULL_HANDLE;
    }
    return pool;
}

VkDescriptorSet VulkanFrames::allocDescriptorSet(VkDescriptorSetLayout layout) {
    ensureFrame();
    Slot& slot = slots_[frameIndex()];
    slot.used = true;
    Arena& arena = slot.arenas[lane()];
    for (;;) {
        const bool fresh = arena.activeDescriptorPool == arena.descriptorPools.size();
        if (fresh) {
            VkDescriptorPool pool = createDescriptorPool();
            if (pool == VK_NULL_HANDLE) return VK_NULL_HANDLE;
            arena.descriptorPools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        info.descriptorPool = arena.descriptorPools[arena.activeDescriptorPool];
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkResult res = vkAllocateDescriptorSets(context_->device(), &info, &set);
        if (res == VK_SUCCESS) return set;
        if (fresh || (res != VK_ERROR_OUT_OF_POOL_MEMORY && res != VK_ERROR_FRAGMENTED_POOL)) {
            LOG_ERROR("VulkanFrames: vkAllocateDescriptorSets failed (%d)", res);
            return VK_NULL_HANDLE;
        }
        ++arena.activeDescriptorPool;  // this pool is full; move to (or make) the next
    }
}

void VulkanFrames::defer(std::function<void()> destroy) {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pending_.push_back(std::move(destroy));
}

bool VulkanFrames::reclaimCompleted(bool wait) {
    if (!context_ || serial_ == 0) return false;
    Slot& slot = slots_[frameIndex()];
    if (slot.openCommandBuffers > 0) return false;
    // When wait == false, seal any pending post-present retire ticket so an
    // unsubmitted virtual ticket (lastTicket_ + 1) does not keep isComplete()
    // permanently false after a present.
    const uint64_t gfxTicket = wait ? queue().retireTicket() : queue().sealTicket();
    VulkanQueue* compute = context_->asyncComputeQueue();
    const uint64_t compTicket = compute ? compute->lastSubmittedTicket() : 0;
    if (wait) {
        if (gfxTicket > 0 && !queue().wait(gfxTicket)) return false;
        if (compTicket > 0 && compute && !compute->wait(compTicket)) return false;
    } else {
        if (gfxTicket > 0 && !queue().isComplete(gfxTicket)) return false;
        if (compTicket > 0 && compute && !compute->isComplete(compTicket)) return false;
    }
    if (gfxTicket > 0) queue().waitSubmitted(gfxTicket);
    if (compTicket > 0 && compute) compute->waitSubmitted(compTicket);
    releaseRetired(true);
    const bool activeSlotInUse = slot.used || slot.computeUsed;
    for (auto& s : slots_) {
        if (&s == &slot && activeSlotInUse) continue;
        auto defs = std::move(s.deferred);
        s.deferred.clear();
        for (auto& fn : defs) fn();
    }
    if (!activeSlotInUse) {
        auto pend = std::move(pending_);
        pending_.clear();
        for (auto& fn : pend) fn();
    }

    for (auto& s : slots_) {
        // Never wipe the currently active frame slot's arenas while other
        // subsystems in this frame may still hold upload slices or descriptors.
        if (&s == &slot && activeSlotInUse) continue;
        s.ticket = gfxTicket;
        s.computeTicket = compTicket;
        recycle(s);
    }
    return true;
}

VulkanFrames::HookId VulkanFrames::addFrameEndHook(std::function<void()> hook) {
    const HookId id = nextHookId_++;
    frameEndHooks_.emplace_back(id, std::move(hook));
    return id;
}

void VulkanFrames::removeFrameEndHook(HookId id) {
    frameEndHooks_.erase(std::remove_if(frameEndHooks_.begin(), frameEndHooks_.end(),
                                        [id](const auto& h) { return h.first == id; }),
                         frameEndHooks_.end());
}

} // namespace bro::render
