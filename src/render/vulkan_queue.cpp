#include "render/vulkan_queue.h"
#include "render/gpu_breadcrumbs.h"
#include "render/vulkan_debug.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <algorithm>
#include <chrono>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__) || defined(__APPLE__)
#include <pthread.h>
#endif

namespace bro::render {

namespace {

// Every live queue by its timeline, so a batch that waits on another queue's
// timeline can be held until that queue has submitted the value. Waiters hold
// a reference count so shutdown() never destroys a queue while another queue's
// thread is waiting on it.
struct RegisteredQueue {
    VkSemaphore timeline = VK_NULL_HANDLE;
    VulkanQueue* queue = nullptr;
    uint32_t waiters = 0;
};
std::mutex gQueuesMutex;
std::condition_variable gQueuesCv;
std::vector<RegisteredQueue> gQueues;

// Every queue's vkQueueSubmit (and vkQueuePresentKHR on Windows), one at a
// time. Each queue's thread still makes its own calls (no caller waits for
// one), but two queues' submits never run at once: on NVIDIA's Windows driver
// a submission to the async compute queue made while the graphics queue's
// thread was in its own submit or present hung the GPU now and then (a TDR,
// no fault reported): the planet's boot, its rivers' background job beside
// presented frames, lost the device in 4 of 6 windowed launches, 0 of 6 with
// the calls taken in turn. On non-Windows platforms vkQueuePresentKHR stays
// outside this mutex so vsync/compositor present stalls do not block async
// compute or upload submissions.
std::mutex gDriverCallsMutex;

void registerQueue(VkSemaphore timeline, VulkanQueue* queue) {
    std::lock_guard<std::mutex> lock(gQueuesMutex);
    gQueues.push_back(RegisteredQueue{timeline, queue, 0});
}

void unregisterQueue(VulkanQueue* queue) {
    std::unique_lock<std::mutex> lock(gQueuesMutex);
    for (auto& entry : gQueues) {
        if (entry.queue == queue) entry.queue = nullptr;
    }
    // Our thread has already exited (running_ == false and doneCv_ notified),
    // so any in-flight holdForOtherQueues waiter returns immediately.
    gQueuesCv.wait(lock, [&] {
        for (const auto& entry : gQueues) {
            if (entry.queue == nullptr && entry.waiters > 0) return false;
        }
        return true;
    });
    std::erase_if(gQueues, [](const RegisteredQueue& entry) {
        return entry.queue == nullptr && entry.waiters == 0;
    });
}

// "bro-vkqueue" in debuggers, profilers and top.
void nameThisThread() {
#if defined(__linux__)
    pthread_setname_np(pthread_self(), "bro-vkqueue");
#elif defined(__APPLE__)
    pthread_setname_np("bro-vkqueue");
#elif defined(_WIN32)
    using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    if (HMODULE kernel = GetModuleHandleW(L"kernel32.dll"))
        if (auto fn = reinterpret_cast<SetDescription>(
                reinterpret_cast<void*>(GetProcAddress(kernel, "SetThreadDescription"))))
            fn(GetCurrentThread(), L"bro-vkqueue");
#endif
}

}  // namespace

VulkanQueue::~VulkanQueue() {
    shutdown();
}

bool VulkanQueue::init(VkDevice device, VkQueue graphicsQueue, VkQueue presentQueue,
                       uint32_t graphicsFamily) {
    device_ = device;
    queue_ = graphicsQueue;
    presentQueue_ = presentQueue ? presentQueue : graphicsQueue;
    deviceLost_.store(false, std::memory_order_relaxed);

    VkSemaphoreTypeCreateInfo typeInfo{};
    typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    typeInfo.initialValue = 0;
    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semInfo.pNext = &typeInfo;
    if (vkCreateSemaphore(device_, &semInfo, nullptr, &timeline_) != VK_SUCCESS) {
        LOG_ERROR("VulkanQueue: failed to create the queue timeline semaphore");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = false;
        running_ = true;
        lastTicket_ = submittedTicket_ = 0;
        issuedTicket_.store(0, std::memory_order_relaxed);
        presentedSince_ = false;
        queuedOps_ = doneOps_ = presentsQueued_ = presentsDone_ = 0;
        queuedFences_.clear();
    }
    thread_ = std::thread(&VulkanQueue::run, this);
    registerQueue(timeline_, this);

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = graphicsFamily;
    if (vkCreateCommandPool(device_, &poolInfo, nullptr, &immediatePool_) != VK_SUCCESS) {
        LOG_ERROR("VulkanQueue: failed to create the immediate command pool");
        return false;
    }
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = immediatePool_;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device_, &allocInfo, &immediateCmd_) != VK_SUCCESS) {
        LOG_ERROR("VulkanQueue: failed to allocate the immediate command buffer");
        return false;
    }
    return true;
}

void VulkanQueue::shutdown() {
    if (device_ == VK_NULL_HANDLE) return;
    if (thread_.joinable()) {
        waitIdle();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        workCv_.notify_all();
        thread_.join();  // after making everything still queued
        unregisterQueue(this);
    }
    for (VkFence fence : std::exchange(lateFences_, {}))
        if (isDeviceLost() || vkWaitForFences(device_, 1, &fence, VK_TRUE, 5'000'000'000ull) == VK_SUCCESS)
            vkDestroyFence(device_, fence, nullptr);
    if (immediatePool_ != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device_, immediatePool_, nullptr);
        immediatePool_ = VK_NULL_HANDLE;
        immediateCmd_ = VK_NULL_HANDLE;
    }
    if (timeline_ != VK_NULL_HANDLE) {
        vkDestroySemaphore(device_, timeline_, nullptr);
        timeline_ = VK_NULL_HANDLE;
    }
    device_ = VK_NULL_HANDLE;
}

void VulkanQueue::noteFailure(const char* where, VkResult res) {
    if (res == VK_ERROR_DEVICE_LOST) {
        if (!deviceLost_.exchange(true, std::memory_order_relaxed)) {
            // The driver's reason is not in the VkResult (deviceFault has
            // what it will say). Seen: a submission
            // run past the OS's GPU watchdog (about 2 s on Windows), and on
            // macOS the GPU out of memory (MoltenVK logs "[mvk-error] ...
            // kIOGPUCommandBufferCallbackErrorOutOfMemory"), several games on
            // one 16 GB Mac.
            LOG_ERROR("VulkanQueue: device lost (VK_ERROR_DEVICE_LOST) in %s "
                      "(a submission ran past the GPU watchdog, or GPU memory ran out)%s; %s",
                      where, deviceFault(device_).c_str(), gpuBreadcrumbsWhere().c_str());
        }
        return;
    }
    LOG_ERROR("VulkanQueue: %s failed (%d)", where, res);
}

uint64_t VulkanQueue::submit(const QueueSubmit& batch) {
    if (isDeviceLost()) return 0;
    Op op;
    Op::Batch b;
    for (const auto& w : batch.waits) {
        b.waitSems.push_back(w.semaphore);
        b.waitStages.push_back(w.stages);
        b.waitValues.push_back(w.value);
    }
    b.commandBuffers = batch.commandBuffers;
    for (const auto& sig : batch.signals) {
        b.signalSems.push_back(sig.semaphore);
        b.signalValues.push_back(sig.value);
    }
    op.batches.push_back(std::move(b));
    return enqueue(std::move(op));
}

VkResult VulkanQueue::submitForeign(uint32_t count, const VkSubmitInfo* batches, VkFence fence) {
    if (isDeviceLost()) return VK_ERROR_DEVICE_LOST;
    // Copied: the caller's arrays and pNext chain are gone once this returns..
    Op op;
    op.fence = fence;
    for (uint32_t i = 0; i < count; ++i) {
        const VkSubmitInfo& in = batches[i];
        Op::Batch b;
        b.waitSems.assign(in.pWaitSemaphores, in.pWaitSemaphores + in.waitSemaphoreCount);
        b.waitStages.assign(in.pWaitDstStageMask, in.pWaitDstStageMask + in.waitSemaphoreCount);
        b.waitValues.assign(in.waitSemaphoreCount, 0);
        b.commandBuffers.assign(in.pCommandBuffers, in.pCommandBuffers + in.commandBufferCount);
        b.signalSems.assign(in.pSignalSemaphores, in.pSignalSemaphores + in.signalSemaphoreCount);
        b.signalValues.assign(in.signalSemaphoreCount, 0);
        for (auto* next = static_cast<const VkBaseInStructure*>(in.pNext); next; next = next->pNext) {
            if (next->sType == VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO) {
                b.protectedSubmit = reinterpret_cast<const VkProtectedSubmitInfo*>(next)->protectedSubmit;
            } else if (next->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
                const auto* t = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(next);
                for (uint32_t k = 0; k < t->waitSemaphoreValueCount && k < in.waitSemaphoreCount; ++k)
                    b.waitValues[k] = t->pWaitSemaphoreValues[k];
                for (uint32_t k = 0; k < t->signalSemaphoreValueCount && k < in.signalSemaphoreCount; ++k)
                    b.signalValues[k] = t->pSignalSemaphoreValues[k];
            } else {
                LOG_ERROR("VulkanQueue: foreign submit chains structure type %d, which is dropped",
                          static_cast<int>(next->sType));
            }
        }
        op.batches.push_back(std::move(b));
    }
    if (op.batches.empty()) op.batches.emplace_back();
    return enqueue(std::move(op)) != 0 ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

VkResult VulkanQueue::present(const VkPresentInfoKHR& info, std::function<void(VkResult)> onResult) {
    if (isDeviceLost()) return VK_ERROR_DEVICE_LOST;
    Op op;
    op.kind = Op::Kind::Present;
    // Copied, as the chain is the caller's: the ids a present is waited on by.
    for (auto* next = static_cast<const VkBaseInStructure*>(info.pNext); next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR) {
            const auto* ids = reinterpret_cast<const VkPresentIdKHR*>(next);
            if (ids->pPresentIds) op.presentIds.assign(ids->pPresentIds, ids->pPresentIds + ids->swapchainCount);
        } else {
            LOG_ERROR("VulkanQueue: a present chains structure type %d, which is dropped",
                      static_cast<int>(next->sType));
        }
    }
    op.presentWaits.assign(info.pWaitSemaphores, info.pWaitSemaphores + info.waitSemaphoreCount);
    op.swapchains.assign(info.pSwapchains, info.pSwapchains + info.swapchainCount);
    op.imageIndices.assign(info.pImageIndices, info.pImageIndices + info.swapchainCount);
    op.onPresent = std::move(onResult);
    return enqueue(std::move(op)) != 0 ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

uint64_t VulkanQueue::enqueue(Op&& op) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (isDeviceLost() || !running_) return 0;
    uint64_t ticket = 0;
    if (op.kind == Op::Kind::Present) {
        presentedSince_ = true;
        ++presentsQueued_;
        ticket = 1;
    } else {
        // The queue's timeline signal rides on the last batch.
        ticket = ++lastTicket_;
        issuedTicket_.store(ticket, std::memory_order_relaxed);
        op.ticket = ticket;
        Op::Batch& last = op.batches.back();
        last.signalSems.push_back(timeline_);
        last.signalValues.push_back(ticket);
        presentedSince_ = false;
    }
    ++queuedOps_;
    if (op.fence != VK_NULL_HANDLE) {
        std::erase(failedFences_, op.fence);
        queuedFences_.push_back(op.fence);
    }
    pending_.push_back(std::move(op));
    lock.unlock();
    workCv_.notify_one();
    return ticket;
}

void VulkanQueue::run() {
    nameThisThread();
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        workCv_.wait(lock, [&] { return stop_ || !pending_.empty(); });
        if (pending_.empty()) break;  // stopping, and everything queued is made
        const bool present = pending_.front().kind == Op::Kind::Present;
        uint64_t ticket = 0;
        VkFence fence = VK_NULL_HANDLE;
        bool ok = true;
        {
            Op op = std::move(pending_.front());
            pending_.pop_front();
            ticket = op.ticket;
            fence = op.fence;
            lock.unlock();
            ok = execute(op);
        }
        lock.lock();
        if (fence != VK_NULL_HANDLE) {
            auto it = std::find(queuedFences_.begin(), queuedFences_.end(), fence);
            if (it != queuedFences_.end()) queuedFences_.erase(it);
            if (!ok) failedFences_.push_back(fence);
        }
        if (present) ++presentsDone_;
        else submittedTicket_ = std::max(submittedTicket_, ticket);
        ++doneOps_;
        doneCv_.notify_all();
    }
    running_ = false;
    doneCv_.notify_all();
}

bool VulkanQueue::execute(Op& op) {
    if (op.kind == Op::Kind::Present) {
#if defined(_WIN32)
        std::lock_guard<std::mutex> driver(gDriverCallsMutex);
#endif
        VkPresentInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        info.waitSemaphoreCount = static_cast<uint32_t>(op.presentWaits.size());
        info.pWaitSemaphores = op.presentWaits.data();
        info.swapchainCount = static_cast<uint32_t>(op.swapchains.size());
        info.pSwapchains = op.swapchains.data();
        info.pImageIndices = op.imageIndices.data();
        VkPresentIdKHR ids{};
        if (!op.presentIds.empty()) {
            ids.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR;
            ids.swapchainCount = static_cast<uint32_t>(op.presentIds.size());
            ids.pPresentIds = op.presentIds.data();
            info.pNext = &ids;
        }
        VkResult res = isDeviceLost() ? VK_ERROR_DEVICE_LOST : vkQueuePresentKHR(presentQueue_, &info);
        if (res == VK_ERROR_DEVICE_LOST) noteFailure("vkQueuePresentKHR", res);
        if (op.onPresent) op.onPresent(res);
        return res == VK_SUCCESS || res == VK_SUBOPTIMAL_KHR;
    }
    // Held before the driver lock: the other queue's thread takes it to make
    // the submission this one waits for.
    holdForOtherQueues(op);
    VkResult res = VK_ERROR_DEVICE_LOST;
    if (!isDeviceLost()) {
        std::lock_guard<std::mutex> driver(gDriverCallsMutex);
        res = submitOp(op);
    }
    if (res == VK_SUCCESS) return true;
    noteFailure(op.fence != VK_NULL_HANDLE || op.batches.size() > 1 ? "foreign vkQueueSubmit" : "vkQueueSubmit",
                res);
    signalAnyway(op.ticket);
    return false;
}

VkResult VulkanQueue::submitOp(Op& op) {
    const size_t n = op.batches.size();
    std::vector<VkSubmitInfo> infos(n);
    std::vector<VkTimelineSemaphoreSubmitInfo> timelines(n);
    std::vector<VkProtectedSubmitInfo> protects(n);
    for (size_t i = 0; i < n; ++i) {
        Op::Batch& b = op.batches[i];
        VkTimelineSemaphoreSubmitInfo& t = timelines[i];
        t.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        t.waitSemaphoreValueCount = static_cast<uint32_t>(b.waitValues.size());
        t.pWaitSemaphoreValues = b.waitValues.data();
        t.signalSemaphoreValueCount = static_cast<uint32_t>(b.signalValues.size());
        t.pSignalSemaphoreValues = b.signalValues.data();
        if (b.protectedSubmit) {
            protects[i].sType = VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO;
            protects[i].protectedSubmit = VK_TRUE;
            t.pNext = &protects[i];
        }
        VkSubmitInfo& info = infos[i];
        info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info.pNext = &t;
        info.waitSemaphoreCount = static_cast<uint32_t>(b.waitSems.size());
        info.pWaitSemaphores = b.waitSems.data();
        info.pWaitDstStageMask = b.waitStages.data();
        info.commandBufferCount = static_cast<uint32_t>(b.commandBuffers.size());
        info.pCommandBuffers = b.commandBuffers.data();
        info.signalSemaphoreCount = static_cast<uint32_t>(b.signalSems.size());
        info.pSignalSemaphores = b.signalSems.data();
    }
    return vkQueueSubmit(queue_, static_cast<uint32_t>(n), infos.data(), op.fence);
}

// A failed submission's ticket still completes, so nothing waits on it for
// good: an empty batch signals it in order; failing that (device loss), the
// host signals it once the ticket before it is done.
void VulkanQueue::signalAnyway(uint64_t ticket) {
    if (!isDeviceLost()) {
        VkTimelineSemaphoreSubmitInfo t{};
        t.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        t.signalSemaphoreValueCount = 1;
        t.pSignalSemaphoreValues = &ticket;
        VkSubmitInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info.pNext = &t;
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &timeline_;
        std::lock_guard<std::mutex> driver(gDriverCallsMutex);
        if (vkQueueSubmit(queue_, 1, &info, VK_NULL_HANDLE) == VK_SUCCESS) return;
    }
    if (ticket > 1 && !isDeviceLost()) {
        const uint64_t before = ticket - 1;
        VkSemaphoreWaitInfo wait{};
        wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline_;
        wait.pValues = &before;
        vkWaitSemaphores(device_, &wait, 2'000'000'000ull);
    }
    if (timeline_ != VK_NULL_HANDLE) {
        VkSemaphoreSignalInfo signal{};
        signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        signal.semaphore = timeline_;
        signal.value = ticket;
        vkSignalSemaphore(device_, &signal);
    }
}

// A wait on another queue's timeline is submitted only once that queue has
// submitted the value: the driver then never sees a wait before its signal.
void VulkanQueue::holdForOtherQueues(const Op& op) {
    for (const Op::Batch& b : op.batches) {
        for (size_t i = 0; i < b.waitSems.size(); ++i) {
            if (b.waitSems[i] == timeline_ || b.waitValues[i] == 0) continue;
            VulkanQueue* other = nullptr;
            {
                std::lock_guard<std::mutex> lock(gQueuesMutex);
                for (auto& entry : gQueues) {
                    if (entry.timeline == b.waitSems[i] && entry.queue != nullptr) {
                        other = entry.queue;
                        ++entry.waiters;
                        break;
                    }
                }
            }
            if (!other) continue;
            other->waitSubmitted(b.waitValues[i]);
            {
                std::lock_guard<std::mutex> lock(gQueuesMutex);
                for (auto& entry : gQueues) {
                    if (entry.timeline == b.waitSems[i] && entry.waiters > 0) {
                        if (--entry.waiters == 0) gQueuesCv.notify_all();
                        break;
                    }
                }
            }
        }
    }
}

void VulkanQueue::waitSubmitted(uint64_t ticket) {
    std::unique_lock<std::mutex> lock(mutex_);
    doneCv_.wait(lock, [&] { return submittedTicket_ >= ticket || ticket > lastTicket_ || !running_; });
}

void VulkanQueue::drain() {
    std::unique_lock<std::mutex> lock(mutex_);
    const uint64_t target = queuedOps_;
    doneCv_.wait(lock, [&] { return doneOps_ >= target || !running_; });
}

bool VulkanQueue::fenceQueued(VkFence fence) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::find(queuedFences_.begin(), queuedFences_.end(), fence) != queuedFences_.end();
}

bool VulkanQueue::fenceFailed(VkFence fence) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::find(failedFences_.begin(), failedFences_.end(), fence) != failedFences_.end();
}

void VulkanQueue::clearFailedFence(VkFence fence) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase(failedFences_, fence);
}

void VulkanQueue::waitFenceSubmitted(VkFence fence) {
    std::unique_lock<std::mutex> lock(mutex_);
    doneCv_.wait(lock, [&] {
        return !running_ || std::find(queuedFences_.begin(), queuedFences_.end(), fence) == queuedFences_.end();
    });
}

bool VulkanQueue::waitCompletionHandlers(uint64_t timeoutNs) {
    if (device_ == VK_NULL_HANDLE || isDeviceLost()) return false;
    VkFenceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    if (vkCreateFence(device_, &info, nullptr, &fence) != VK_SUCCESS) return false;
    bool ok = submitForeign(0, nullptr, fence) == VK_SUCCESS;
    bool failed = !ok;
    if (ok) {
        waitFenceSubmitted(fence);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = std::find(failedFences_.begin(), failedFences_.end(), fence);
            if (it != failedFences_.end()) {
                failedFences_.erase(it);
                failed = true;
            }
        }
        ok = !failed && vkWaitForFences(device_, 1, &fence, VK_TRUE, timeoutNs) == VK_SUCCESS;
    }
    // (A fence still pending is not destroyed yet: the queue may still signal it.)
    if (ok || failed || isDeviceLost()) {
        vkDestroyFence(device_, fence, nullptr);
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        lateFences_.push_back(fence);
    }
    return ok;
}

void VulkanQueue::waitPresented() {
    std::unique_lock<std::mutex> lock(mutex_);
    const uint64_t target = presentsQueued_;
    doneCv_.wait(lock, [&] { return presentsDone_ >= target || !running_; });
}

void VulkanQueue::waitPresentIdle() {
    drain();
    if (isDeviceLost() || presentQueue_ == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> driver(gDriverCallsMutex);
    if (!isDeviceLost()) vkQueueWaitIdle(presentQueue_);
}

uint64_t VulkanQueue::completedTicket() const {
    uint64_t value = 0;
    if (timeline_ != VK_NULL_HANDLE)
        vkGetSemaphoreCounterValue(device_, timeline_, &value);
    return value;
}

uint64_t VulkanQueue::lastSubmittedTicket() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastTicket_;
}

uint64_t VulkanQueue::retireTicket() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastTicket_ + (presentedSince_ ? 1 : 0);
}

uint64_t VulkanQueue::sealTicket() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!presentedSince_) return lastTicket_;
    }
    const uint64_t ticket = submit(QueueSubmit{});
    return ticket != 0 ? ticket : retireTicket();
}

bool VulkanQueue::wait(uint64_t ticket, uint64_t timeoutNs) {
    if (ticket == 0 || timeline_ == VK_NULL_HANDLE) return true;
    if (isDeviceLost()) return false;
    if (ticket > lastSubmittedTicket() && submit(QueueSubmit{}) < ticket) {
        if (!isDeviceLost()) {
            LOG_ERROR("VulkanQueue: waiting for ticket %llu that will never be submitted",
                      static_cast<unsigned long long>(ticket));
        }
        return false;
    }
    VkSemaphoreWaitInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    info.semaphoreCount = 1;
    info.pSemaphores = &timeline_;
    info.pValues = &ticket;
    // A wait's success is believed once the timeline itself has the ticket. Under MoltenVK a
    // wait can succeed early after one that timed out (a step of the pumped wait below): short
    // reads after a 40 ms dispatch returned the bytes of the read before them, four in ten.
    // (Still no longer than `ns`, so that the page is pumped between steps.)
    const auto waitFor = [&](uint64_t ns) {
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            const VkResult r = vkWaitSemaphores(device_, &info, ns);
            if (r != VK_SUCCESS || completedTicket() >= ticket) return r;
            if (isDeviceLost()) return VK_ERROR_DEVICE_LOST;
            if (ns != UINT64_MAX && std::chrono::steady_clock::now() - start >= std::chrono::nanoseconds(ns))
                return VK_TIMEOUT;
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    };
    VkResult res;
    if (timeoutNs == UINT64_MAX && util::pumpsWhileWaiting()) {
        // The page thread: waited in steps, the window's messages let in
        // between them (util/page_pump.h; a GPU wait draws nothing of the
        // page). A script's own wait (a kernel's dispatch or read) may draw
        // the splash, and many short ones in a row pump too.
        constexpr uint64_t kStepNs = uint64_t{util::kPumpIntervalMs} * 1'000'000;
        const bool script = util::inScriptGpuWait();
        const util::PumpReason reason = script ? util::PumpReason::Interrupt : util::PumpReason::GpuWait;
        if (script && util::msSinceLastPagePump() >= util::kPumpIntervalMs) util::pumpPageThread(reason);
        while ((res = waitFor(kStepNs)) == VK_TIMEOUT && !isDeviceLost()) {
            util::pumpPageThread(reason);
        }
    } else {
        res = waitFor(timeoutNs);
    }
    if (res != VK_SUCCESS && res != VK_TIMEOUT) noteFailure("waiting for ticket", res);
    return res == VK_SUCCESS;
}

bool VulkanQueue::submitImmediate(const std::function<void(VkCommandBuffer)>& record) {
    if (device_ == VK_NULL_HANDLE || isDeviceLost()) return false;
    std::lock_guard<std::mutex> lock(immediateMutex_);
    if (vkResetCommandPool(device_, immediatePool_, 0) != VK_SUCCESS) return false;

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(immediateCmd_, &begin) != VK_SUCCESS) return false;
    record(immediateCmd_);
    if (vkEndCommandBuffer(immediateCmd_) != VK_SUCCESS) return false;

    QueueSubmit batch;
    batch.commandBuffers.push_back(immediateCmd_);
    const uint64_t ticket = submit(batch);
    if (ticket == 0) return false;
    const bool ok = wait(ticket);
    // Ensure vkQueueSubmit has returned on the queue thread before the next
    // submitImmediate() resets immediatePool_ (Lavapipe can signal early).
    waitSubmitted(ticket);
    return ok;
}

} // namespace bro::render
