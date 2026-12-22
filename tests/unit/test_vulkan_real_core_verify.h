#pragma once

// Direct Real-Code Vulkan 2D Frame-Core Verification:
// Exercises the REAL production bro::render::VulkanContext, VulkanQueue,
// VulkanFrames, and VulkanSwapchain::chooseCompositeAlpha directly against
// concurrency, timeline-ordering, cross-queue synchronization, arena alignment/
// rollover, descriptor pool rollover, frame-end hook re-entrancy, active-slot
// reclaim safety, and Vulkan validation-layer invariants.

#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "render/vulkan_frames.h"
#include "render/vulkan_queue.h"
#include "render/vulkan_swapchain.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

#ifdef VK_NO_PROTOTYPES
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName);
#endif

namespace bro::vulkan_real_core {

inline int runRealVulkan2DFrameCoreTests() {
    std::cout << "[vulkan-real-core] Direct real-code VulkanQueue / VulkanFrames / VulkanSwapchain verification"
              << std::endl;
    std::atomic<int> failures{0};
    std::mutex logMu;

    auto chk = [&](bool cond, const char* expr, int line) {
        if (!cond) {
            std::lock_guard<std::mutex> lk(logMu);
            std::cerr << "  FAIL [vulkan-real-core]: " << expr << " (line " << line << ")" << std::endl;
            failures.fetch_add(1, std::memory_order_relaxed);
        }
    };
#define VK_REAL_CHECK(c) chk((c), #c, __LINE__)

    // 1. Exhaustive 32-case specification proof of real VulkanSwapchain::chooseCompositeAlpha
    //    across all 2^4 = 16 VkCompositeAlphaFlagsKHR bitmasks x {opaque, transparent}.
    {
        const VkCompositeAlphaFlagBitsKHR kBits[4] = {
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        };
        for (uint32_t mask = 0; mask < 16u; ++mask) {
            VkCompositeAlphaFlagsKHR supported = 0;
            for (int b = 0; b < 4; ++b) {
                if ((mask >> b) & 1u) supported |= kBits[b];
            }
            for (bool transparent : {false, true}) {
                const VkCompositeAlphaFlagBitsKHR picked =
                    render::VulkanSwapchain::chooseCompositeAlpha(supported, transparent);
                // Result must always be a single valid composite-alpha bit.
                VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ||
                              picked == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR ||
                              picked == VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR ||
                              picked == VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
                if (supported != 0) {
                    // Must always choose a supported mode when at least one is offered.
                    VK_REAL_CHECK((supported & picked) != 0);
                    if (transparent) {
                        if (supported & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
                        } else if (supported & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
                        } else if (supported & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
                        } else {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR);
                        }
                    } else {
                        if (supported & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
                        } else if (supported & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
                        } else if (supported & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
                        } else {
                            VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR);
                        }
                    }
                } else {
                    VK_REAL_CHECK(picked == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
                }
            }
        }
    }

    // 2. Real headless VulkanContext + VulkanQueue + VulkanFrames stress & invariant verification
    render::VulkanContextConfig cfg;
    cfg.headless = true;
    cfg.enableValidation = !render::getAvailableValidationLayers().empty();
    const uint32_t valErrorsBefore = render::vulkanValidationErrorCount();
    bool hasAsyncCompute = false;
    bool vulkanAvailable = false;

    // Inner scope ensures ~VulkanContext() (including vkDestroyDevice) runs BEFORE checking
    // vulkanValidationErrorCount(), so any unfreed-handle leak errors are caught!
    {
        render::VulkanContext ctx(cfg);
        if (!ctx.init()) {
            std::cout << "  [skip] headless Vulkan device unavailable; ran 32-case Swapchain spec checks" << std::endl;
            return failures.load(std::memory_order_relaxed);
        }
        vulkanAvailable = true;

        auto& queue = ctx.queue();
        auto& frames = ctx.frames();
        VkDevice dev = ctx.device();

        auto pfnCreateFence = reinterpret_cast<PFN_vkCreateFence>(vkGetDeviceProcAddr(dev, "vkCreateFence"));
        auto pfnWaitForFences = reinterpret_cast<PFN_vkWaitForFences>(vkGetDeviceProcAddr(dev, "vkWaitForFences"));
        auto pfnDestroyFence = reinterpret_cast<PFN_vkDestroyFence>(vkGetDeviceProcAddr(dev, "vkDestroyFence"));
        auto pfnCreateDsl = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
            vkGetDeviceProcAddr(dev, "vkCreateDescriptorSetLayout"));
        auto pfnDestroyDsl = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
            vkGetDeviceProcAddr(dev, "vkDestroyDescriptorSetLayout"));
        VK_REAL_CHECK(pfnCreateFence && pfnWaitForFences && pfnDestroyFence && pfnCreateDsl && pfnDestroyDsl);
        if (!pfnCreateFence || !pfnWaitForFences || !pfnDestroyFence || !pfnCreateDsl || !pfnDestroyDsl) {
            return failures.load(std::memory_order_relaxed);
        }

    // 2A. Multi-threaded VulkanQueue submission monotonicity, fence lifecycle, and waitCompletionHandlers
    {
        constexpr int kThreads = 4;
        constexpr int kPerThread = 16;
        std::mutex vecMu;
        std::vector<uint64_t> allTickets;
        allTickets.reserve(kThreads * kPerThread);
        std::vector<std::thread> workers;
        for (int th = 0; th < kThreads; ++th) {
            workers.emplace_back([&] {
                uint64_t prev = 0;
                for (int i = 0; i < kPerThread; ++i) {
                    render::QueueSubmit emptyBatch{};
                    const uint64_t t = queue.submit(emptyBatch);
                    VK_REAL_CHECK(t > prev);
                    prev = t;
                    {
                        std::lock_guard<std::mutex> lk(vecMu);
                        allTickets.push_back(t);
                    }
                }
            });
        }
        for (auto& w : workers) w.join();
        std::sort(allTickets.begin(), allTickets.end());
        VK_REAL_CHECK(allTickets.size() == kThreads * kPerThread);
        for (size_t i = 1; i < allTickets.size(); ++i) {
            VK_REAL_CHECK(allTickets[i] == allTickets[i - 1] + 1);
        }
        VK_REAL_CHECK(queue.wait(allTickets.back()));
        for (uint64_t t : allTickets) {
            VK_REAL_CHECK(queue.isComplete(t));
        }
        VK_REAL_CHECK(queue.lastSubmittedTicket() >= allTickets.back());

        // submitForeign with an explicit VkFence + waitFenceSubmitted + waitCompletionHandlers
        VkFenceCreateInfo fi{};
        fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence fence = VK_NULL_HANDLE;
        VK_REAL_CHECK(pfnCreateFence(dev, &fi, nullptr, &fence) == VK_SUCCESS);
        VK_REAL_CHECK(queue.submitForeign(0, nullptr, fence) == VK_SUCCESS);
        queue.waitFenceSubmitted(fence);
        VK_REAL_CHECK(!queue.fenceQueued(fence));
        VK_REAL_CHECK(!queue.fenceFailed(fence));
        VK_REAL_CHECK(pfnWaitForFences(dev, 1, &fence, VK_TRUE, 5'000'000'000ull) == VK_SUCCESS);
        pfnDestroyFence(dev, fence, nullptr);

        VK_REAL_CHECK(queue.waitCompletionHandlers(5'000'000'000ull));

        // Multi-batch submitForeign + retireTicket() / sealTicket() monotonicity
        VkSubmitInfo twoBatches[2]{};
        twoBatches[0].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        twoBatches[1].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        VkFence fence2 = VK_NULL_HANDLE;
        VK_REAL_CHECK(pfnCreateFence(dev, &fi, nullptr, &fence2) == VK_SUCCESS);
        VK_REAL_CHECK(queue.submitForeign(2, twoBatches, fence2) == VK_SUCCESS);
        queue.waitFenceSubmitted(fence2);
        const uint64_t tLast = queue.lastSubmittedTicket();
        const uint64_t tRetire = queue.retireTicket();
        const uint64_t tSeal = queue.sealTicket();
        VK_REAL_CHECK(tRetire >= tLast);
        VK_REAL_CHECK(tSeal >= tLast);
        VK_REAL_CHECK(queue.wait(tSeal));
        VK_REAL_CHECK(pfnWaitForFences(dev, 1, &fence2, VK_TRUE, 5'000'000'000ull) == VK_SUCCESS);
        pfnDestroyFence(dev, fence2, nullptr);
    }

    // 2B. Cross-queue timeline synchronization (holdForOtherQueues: pipelined graphics waits on async compute!)
    if (render::VulkanQueue* compute = ctx.asyncComputeQueue()) {
        hasAsyncCompute = true;
        frames.beginFrame();
        std::vector<std::pair<uint64_t, uint64_t>> pairs;
        for (int i = 0; i < 6; ++i) {
            VkCommandBuffer ccmd = frames.beginComputeCommands();
            VkCommandBuffer gcmd = frames.beginCommands();
            VK_REAL_CHECK(ccmd != VK_NULL_HANDLE && gcmd != VK_NULL_HANDLE);
            // Submit compute and immediately enqueue graphics waiting on `ct` without waiting
            // in between so the queue threads genuinely contend on holdForOtherQueues!
            const uint64_t ct = frames.submitCompute(ccmd);
            VK_REAL_CHECK(ct > 0);
            const uint64_t gt = frames.submit(
                gcmd,
                {render::SemaphoreWait{compute->timeline(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ct}});
            VK_REAL_CHECK(gt > 0);
            pairs.emplace_back(ct, gt);
        }
        VK_REAL_CHECK(queue.wait(pairs.back().second));
        for (const auto& [ct, gt] : pairs) {
            VK_REAL_CHECK(compute->isComplete(ct));
            VK_REAL_CHECK(queue.isComplete(gt));
        }
    }

    // 2C. Upload arena alignment, disjointness, multi-chunk rollover (> 4 MiB), and burst shrink-back (> 16 MiB)
    {
        const VkDeviceSize alignments[] = {16, 64, 256, 4096};
        VkBuffer burstBuf = VK_NULL_HANDLE;
        for (int f = 0; f < 6; ++f) {
            frames.beginFrame();
            struct Range { VkBuffer buf; VkDeviceSize lo; VkDeviceSize hi; };
            std::vector<Range> ranges;
            std::vector<VkBuffer> seenBufs;
            for (int k = 0; k < 16; ++k) {
                const VkDeviceSize align = alignments[k % 4];
                const VkDeviceSize sz = (f == 1 && k == 0) ? (5ull * 1024 * 1024)
                                      : (f == 2 && k == 0) ? (18ull * 1024 * 1024)
                                                           : (32u + k * 73u);
                const render::UploadSlice s = frames.allocUpload(sz, align);
                VK_REAL_CHECK(static_cast<bool>(s));
                VK_REAL_CHECK(s.mapped != nullptr);
                VK_REAL_CHECK(s.size == sz);
                VK_REAL_CHECK((s.offset % align) == 0);
                if (std::find(seenBufs.begin(), seenBufs.end(), s.buffer) == seenBufs.end()) {
                    seenBufs.push_back(s.buffer);
                }
                if (f == 2 && k == 0) burstBuf = s.buffer;
                // Verify disjointness from all earlier slices in the same buffer during this frame.
                for (const auto& r : ranges) {
                    if (r.buf == s.buffer) {
                        VK_REAL_CHECK(s.offset >= r.hi || (s.offset + s.size) <= r.lo);
                    }
                }
                ranges.push_back({s.buffer, s.offset, s.offset + s.size});
                std::memset(s.mapped, static_cast<int>(0xA0 + f), std::min<size_t>(sz, 64));
            }
            if (f == 2) {
                // Slot 0 already held a 4 MiB chunk from f==0, so allocating 18 MiB MUST roll over
                // onto a second chunk (followed by small slices fitting in it), giving >= 2 buffers!
                VK_REAL_CHECK(burstBuf != VK_NULL_HANDLE);
                // Force an allocation exceeding the remaining space in the 20 MiB burst chunk -> 2nd distinct buffer
                const render::UploadSlice overflowSlice = frames.allocUpload(3ull * 1024 * 1024, 16);
                VK_REAL_CHECK(static_cast<bool>(overflowSlice));
                if (std::find(seenBufs.begin(), seenBufs.end(), overflowSlice.buffer) == seenBufs.end()) {
                    seenBufs.push_back(overflowSlice.buffer);
                }
                VK_REAL_CHECK(seenBufs.size() >= 2);
            }
            if (f == 4) {
                // Slot 0 was recycled after f==2's >16 MiB burst: burstBuf MUST have been replaced
                // by a consolidated chunk capped at <= 16 MiB (4 * kUploadChunkSize), so a 17 MiB
                // probe MUST allocate a fresh second chunk!
                VK_REAL_CHECK(seenBufs[0] != burstBuf);
                const render::UploadSlice probe17 = frames.allocUpload(17ull * 1024 * 1024, 16);
                VK_REAL_CHECK(static_cast<bool>(probe17));
                VK_REAL_CHECK(probe17.buffer != seenBufs[0]);
            }
            VkCommandBuffer cmd = frames.beginCommands();
            VK_REAL_CHECK(cmd != VK_NULL_HANDLE);
            VK_REAL_CHECK(frames.submit(cmd) > 0);
        }
    }

    // 2D. Descriptor pool automatic rollover (> kDescriptorSetsPerPool = 256 sets in one frame!)
    {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        VkDescriptorSetLayoutCreateInfo li{};
        li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        li.bindingCount = 1;
        li.pBindings = &binding;
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        VK_REAL_CHECK(pfnCreateDsl(dev, &li, nullptr, &layout) == VK_SUCCESS);

        for (int f = 0; f < 3; ++f) {
            frames.beginFrame();
            for (int i = 0; i < 300; ++i) {
                VkDescriptorSet set = frames.allocDescriptorSet(layout);
                VK_REAL_CHECK(set != VK_NULL_HANDLE);
            }
            VkCommandBuffer cmd = frames.beginCommands();
            VK_REAL_CHECK(frames.submit(cmd) > 0);
        }
        VK_REAL_CHECK(frames.reclaimCompleted(/*wait=*/true));
        pfnDestroyDsl(dev, layout, nullptr);
    }

    // 2E. Frame-end hook re-entrancy (self-removal + removing a sibling hook) + active-slot reclaim protection
    {
        frames.beginFrame();
        int hookARuns = 0, hookBRuns = 0, hookCRuns = 0;
        render::VulkanFrames::HookId idA = 0, idB = 0, idC = 0;
        idA = frames.addFrameEndHook([&] {
            ++hookARuns;
            frames.removeFrameEndHook(idB);
            frames.removeFrameEndHook(idA);
        });
        idB = frames.addFrameEndHook([&] { ++hookBRuns; });
        idC = frames.addFrameEndHook([&] {
            ++hookCRuns;
            VkCommandBuffer cmd = frames.beginCommands();
            if (cmd != VK_NULL_HANDLE) frames.submit(cmd);
        });

        int prevDefRan = 0;
        frames.defer([&] { ++prevDefRan; });
        // Closing frame triggers hooks: A runs (removes B and itself), B skipped, C submits cmd.
        frames.beginFrame();
        VK_REAL_CHECK(hookARuns == 1);
        VK_REAL_CHECK(hookBRuns == 0);
        VK_REAL_CHECK(hookCRuns == 1);
        frames.removeFrameEndHook(idC);

        // Active-slot protection: take an upload in the now-active frame AND defer a callback,
        // then call reclaimCompleted(true): previous frame's deferred MUST run, while active
        // frame's pending_ MUST stay deferred until the active frame closes!
        const render::UploadSlice activeSlice = frames.allocUpload(128, 16);
        VK_REAL_CHECK(static_cast<bool>(activeSlice));
        int activeDefRan = 0;
        frames.defer([&] { ++activeDefRan; });
        VK_REAL_CHECK(frames.reclaimCompleted(/*wait=*/true));
        VK_REAL_CHECK(prevDefRan == 1);
        VK_REAL_CHECK(activeDefRan == 0);

        // Now close the active frame and reclaim: activeDefRan MUST run!
        frames.beginFrame();
        VK_REAL_CHECK(frames.reclaimCompleted(/*wait=*/true));
        VK_REAL_CHECK(activeDefRan == 1);

        // Idle-frame deferred callback progress: defer on an idle frame (no GPU cmds/uploads)
        // and verify beginFrame() + reclaimCompleted(true) executes it without hanging or dropping.
        int idleOnlyDef = 0;
        frames.defer([&] { ++idleOnlyDef; });
        frames.beginFrame();
        VK_REAL_CHECK(frames.reclaimCompleted(/*wait=*/true));
        VK_REAL_CHECK(idleOnlyDef == 1);
    }

        frames.shutdown();
    } // ~VulkanContext() runs vkDestroyDevice() here, emitting any leak validation errors!

    const uint32_t valErrorsAfter = render::vulkanValidationErrorCount();
    VK_REAL_CHECK(valErrorsAfter == valErrorsBefore);

    const int totalFailures = failures.load(std::memory_order_relaxed);
    if (totalFailures == 0 && vulkanAvailable) {
        std::cout << "  verified 32 Swapchain composite-alpha cases + real VulkanQueue/VulkanFrames "
                     "(MT submits, "
                  << (hasAsyncCompute ? "pipelined cross-queue timeline sync" : "single-queue")
                  << ", arena rollover & shrink-back, 300-set descriptor rollover, "
                     "hook re-entrancy, active-slot reclaim, post-vkDestroyDevice 0 validation errors)"
                  << std::endl;
    }
#undef VK_REAL_CHECK
    return totalFailures;
}

}  // namespace bro::vulkan_real_core
