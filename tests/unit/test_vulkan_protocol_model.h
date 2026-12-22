#pragma once

// Faithful bounded state-space protocol model checkers for bro's Vulkan runtime:
//   1. VulkanQueue + VulkanFrames (src/render/vulkan_frames.cpp):
//      dual graphics + async compute queues, submittedTicket vs completedTicket
//      driver race, retire()/releaseRetired() + spareComputePools_, open command
//      buffers, borrowed UploadSlice lifetime, idle-frame coalescing,
//      reclaimCompleted(false/true), and shutdown().
//   2. VulkanSwapchain + VulkanQueue + VulkanFrames (src/render/vulkan_swapchain.cpp):
//      acquire binary-semaphore ring (signaled/unsignaled state + submitted race),
//      per-image present semaphores, waitPresented(), retireSwapchainObjects()
//      with waitPresentIdle(), abandonAcquire(ticket) & abandonAcquire(0),
//      recreate(), and cleanup() VUID-vkDestroySurfaceKHR-surface-01266 check.

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace bro::vulkan_model {

// ============================================================================
// Model 1: VulkanQueue + VulkanFrames (src/render/vulkan_frames.cpp)
// ============================================================================

struct FramesFaults {
    bool omit_wait_submitted = false;
    bool omit_shutdown_drain = false;
    bool omit_reclaim_wait_submitted = false;
    bool omit_compute_retire = false;
    bool omit_pending_empty_check = false;
    bool omit_seal_ticket = false;
    bool omit_active_slot_guard_in_reclaim = false;
    bool omit_deferred_retire_when_compute_unused = false;
};

struct DeferredRes {
    int id = 0;
    uint64_t reqGfx = 0;
    uint64_t reqPresent = 0;
    uint64_t reqComp = 0;
};

struct RetiredEntry {
    uint64_t computeTicket = 0;
    bool hasComputePool = false;
    uint64_t computePoolMinTicket = 0;
    uint64_t arenaCompMinTicket = 0;
    std::vector<DeferredRes> deferred;
};

struct SimSlot {
    bool used = false;
    bool computeUsed = false;
    uint32_t openCommandBuffers = 0;
    uint64_t ticket = 0;
    uint64_t computeTicket = 0;
    // Ground-truth GPU, driver-thread, and CPU-borrowed-slice dependencies
    uint64_t gfxPoolMinTicket = 0;
    uint64_t compPoolMinTicket = 0;
    uint64_t arenaGfxMinTicket = 0;
    uint64_t arenaCompMinTicket = 0;
    bool cpuBorrowedSliceAlive = false;  // CPU holds mapped UploadSlice / DescriptorSet until frame closes
    std::vector<DeferredRes> deferred;
};

struct SimVulkanFramesState {
    static constexpr uint32_t kFramesInFlight = 2;

    // Graphics VulkanQueue (three distinct monotonic counters: last, submitted, completed)
    uint64_t gfxLast = 0;
    uint64_t gfxSubmitted = 0;
    uint64_t gfxCompleted = 0;
    bool presentedSince = false;

    // Async compute VulkanQueue
    uint64_t compLast = 0;
    uint64_t compSubmitted = 0;
    uint64_t compCompleted = 0;

    // VulkanFrames state
    uint64_t serial = 0;
    SimSlot slots[kFramesInFlight]{};
    std::vector<DeferredRes> pending;
    std::vector<RetiredEntry> retired;
    uint32_t spareComputePools = 0;
    bool hookArmed = false;

    int nextResId = 1;
    int destroyedCount = 0;
    bool violated = false;
    std::string violation;

    uint32_t frameIndex() const { return static_cast<uint32_t>(serial % kFramesInFlight); }

    uint64_t retireTicket() const { return gfxLast + (presentedSince ? 1 : 0); }

    uint64_t sealTicket() {
        if (presentedSince) {
            ++gfxLast;
            presentedSince = false;
        }
        return gfxLast;
    }

    bool gfxComplete(uint64_t t) const { return t <= gfxCompleted; }
    bool compComplete(uint64_t t) const { return t <= compCompleted; }

    void fail(const std::string& msg) {
        if (!violated) {
            violated = true;
            violation = msg;
        }
    }

    void waitGfx(uint64_t t) {
        if (t == 0) return;
        if (t > gfxLast) {
            gfxLast = t;
            presentedSince = false;
        }
        gfxCompleted = std::max(gfxCompleted, t);
    }

    void waitGfxSubmitted(uint64_t t) {
        if (t == 0 || t > gfxLast) return;
        gfxSubmitted = std::max(gfxSubmitted, t);
    }

    void waitComp(uint64_t t) {
        if (t == 0) return;
        compCompleted = std::max(compCompleted, t);
    }

    void waitCompSubmitted(uint64_t t) {
        if (t == 0 || t > compLast) return;
        compSubmitted = std::max(compSubmitted, t);
    }

    // Ground-truth check: deferred resource destruction requires BOTH GPU completion
    // AND driver-thread submit return (external synchronization on vkQueueSubmit).
    void checkDestroyDeferred(const std::vector<DeferredRes>& defs, const char* where) {
        for (const auto& r : defs) {
            if (gfxCompleted < r.reqGfx || gfxCompleted < r.reqPresent) {
                fail(std::string(where) + ": deferred resource destroyed before graphics/present ticket complete");
            }
            if (gfxSubmitted < r.reqGfx) {
                fail(std::string(where) + ": deferred resource destroyed while graphics vkQueueSubmit still in driver");
            }
            if (compCompleted < r.reqComp) {
                fail(std::string(where) + ": deferred resource destroyed before async compute ticket complete");
            }
            if (compSubmitted < r.reqComp) {
                fail(std::string(where) + ": deferred resource destroyed while compute vkQueueSubmit still in driver");
            }
            ++destroyedCount;
        }
    }

    void pushRetired(RetiredEntry&& r) {
        if (!retired.empty() && r.computeTicket < retired.back().computeTicket) {
            fail("retired_ queue violated monotonic computeTicket ordering");
        }
        retired.push_back(std::move(r));
    }

    void releaseRetired(bool all, const FramesFaults& faults) {
        size_t done = 0;
        for (; done < retired.size(); ++done) {
            RetiredEntry& r = retired[done];
            if (!all && !compComplete(r.computeTicket)) break;
            if (r.hasComputePool) {
                if (!faults.omit_wait_submitted && r.computeTicket > 0) {
                    waitCompSubmitted(r.computeTicket);
                }
                if (compCompleted < r.computePoolMinTicket || compSubmitted < r.computePoolMinTicket) {
                    fail("releaseRetired: reset compute command pool while still in driver/GPU");
                }
                ++spareComputePools;
            }
            checkDestroyDeferred(r.deferred, "releaseRetired");
            if (compCompleted < r.arenaCompMinTicket) {
                fail("releaseRetired: destroyed retired upload/descriptor arena before compute completed");
            }
        }
        retired.erase(retired.begin(), retired.begin() + static_cast<std::ptrdiff_t>(done));
    }

    void retire(SimSlot& slot) {
        if (gfxCompleted < slot.gfxPoolMinTicket || gfxSubmitted < slot.gfxPoolMinTicket) {
            fail("retire: reset graphics command pool while still in driver/GPU");
        }
        if (slot.cpuBorrowedSliceAlive) {
            fail("retire: retired upload/descriptor arena while CPU still holds borrowed slice");
        }
        RetiredEntry r;
        r.computeTicket = slot.computeTicket;
        r.hasComputePool = true;
        r.computePoolMinTicket = slot.compPoolMinTicket;
        r.arenaCompMinTicket = slot.arenaCompMinTicket;
        r.deferred = std::move(slot.deferred);
        pushRetired(std::move(r));

        slot.deferred.clear();
        slot.gfxPoolMinTicket = 0;
        if (spareComputePools > 0) --spareComputePools;
        slot.compPoolMinTicket = 0;
        slot.arenaGfxMinTicket = 0;
        slot.arenaCompMinTicket = 0;
        slot.computeTicket = 0;
        slot.computeUsed = false;
        slot.openCommandBuffers = 0;
        slot.used = false;
    }

    void recycle(SimSlot& slot, const FramesFaults& faults) {
        waitGfx(slot.ticket);
        if (!faults.omit_wait_submitted) {
            waitGfxSubmitted(slot.ticket);
            if (slot.computeTicket > 0) waitCompSubmitted(slot.computeTicket);
        }
        releaseRetired(false, faults);

        if (slot.computeTicket > 0 && !compComplete(slot.computeTicket)) {
            if (slot.computeUsed && !faults.omit_compute_retire) {
                retire(slot);
                return;
            }
            if (!faults.omit_deferred_retire_when_compute_unused) {
                RetiredEntry r;
                r.computeTicket = slot.computeTicket;
                r.hasComputePool = false;
                r.deferred = std::move(slot.deferred);
                slot.deferred.clear();
                pushRetired(std::move(r));
            }
        }

        checkDestroyDeferred(slot.deferred, "recycle");
        slot.deferred.clear();
        slot.computeUsed = false;

        // Ground-truth safety invariants on pool & arena reset
        if (slot.cpuBorrowedSliceAlive) {
            fail("recycle: wiped upload/descriptor arena while CPU still holds borrowed slice");
        }
        if (gfxCompleted < slot.gfxPoolMinTicket || gfxSubmitted < slot.gfxPoolMinTicket) {
            fail("recycle: reset graphics command pool while still in driver/GPU");
        }
        if (compCompleted < slot.compPoolMinTicket || compSubmitted < slot.compPoolMinTicket) {
            fail("recycle: reset compute command pool while still in driver/GPU");
        }
        if (gfxCompleted < slot.arenaGfxMinTicket || compCompleted < slot.arenaCompMinTicket) {
            fail("recycle: reset upload/descriptor arena while GPU still reads it");
        }

        slot.gfxPoolMinTicket = 0;
        slot.compPoolMinTicket = 0;
        slot.arenaGfxMinTicket = 0;
        slot.arenaCompMinTicket = 0;
        slot.openCommandBuffers = 0;
        slot.used = false;
    }

    void beginFrame(const FramesFaults& faults) {
        if (serial > 0) {
            if (hookArmed) {
                hookArmed = false;
                submitGraphics(faults);
                deferResource();
            }
            SimSlot& closing = slots[frameIndex()];
            const SimSlot& nextSlot = slots[(serial + 1) % kFramesInFlight];
            const bool pendingOk = faults.omit_pending_empty_check ? true : pending.empty();
            if (!closing.used && pendingOk && !gfxComplete(nextSlot.ticket)) {
                return;
            }
            // Frame ends: CPU is no longer allowed to hold UploadSlice pointers past beginFrame().
            closing.cpuBorrowedSliceAlive = false;
            // Ground-truth present barrier captured BEFORE sealTicket() (M1).
            const uint64_t truePresentReq = retireTicket();
            closing.ticket = faults.omit_seal_ticket ? gfxLast : sealTicket();
            closing.computeTicket = compLast;
            for (auto& r : pending) {
                r.reqGfx = std::max(r.reqGfx, gfxLast);
                r.reqComp = std::max(r.reqComp, compLast);
                r.reqPresent = std::max(r.reqPresent, truePresentReq);
                closing.deferred.push_back(r);
            }
            pending.clear();
        }
        ++serial;
        recycle(slots[frameIndex()], faults);
    }

    void allocUploadOnly(const FramesFaults& faults) {
        if (serial == 0) beginFrame(faults);
        SimSlot& s = slots[frameIndex()];
        s.used = true;
        s.cpuBorrowedSliceAlive = true;
    }

    void openCmd(const FramesFaults& faults) {
        if (serial == 0) beginFrame(faults);
        SimSlot& s = slots[frameIndex()];
        s.used = true;
        ++s.openCommandBuffers;
    }

    void submitGraphics(const FramesFaults& faults) {
        if (serial == 0) beginFrame(faults);
        SimSlot& s = slots[frameIndex()];
        if (s.openCommandBuffers > 0) --s.openCommandBuffers;
        s.used = true;
        s.cpuBorrowedSliceAlive = true;
        const uint64_t t = ++gfxLast;
        presentedSince = false;
        s.gfxPoolMinTicket = std::max(s.gfxPoolMinTicket, t);
        s.arenaGfxMinTicket = std::max(s.arenaGfxMinTicket, t);
    }

    void submitCompute(const FramesFaults& faults) {
        if (serial == 0) beginFrame(faults);
        SimSlot& s = slots[frameIndex()];
        if (s.openCommandBuffers > 0) --s.openCommandBuffers;
        s.used = true;
        s.computeUsed = true;
        s.cpuBorrowedSliceAlive = true;
        const uint64_t t = ++compLast;
        s.compPoolMinTicket = std::max(s.compPoolMinTicket, t);
        s.arenaCompMinTicket = std::max(s.arenaCompMinTicket, t);
    }

    void present() {
        presentedSince = true;
    }

    void deferResource() {
        DeferredRes r;
        r.id = nextResId++;
        r.reqGfx = gfxLast;
        r.reqComp = compLast;
        r.reqPresent = presentedSince ? (gfxLast + 1) : gfxLast;
        pending.push_back(r);
    }

    bool reclaimCompleted(bool wait, const FramesFaults& faults) {
        if (serial == 0) return false;
        SimSlot& active = slots[frameIndex()];
        if (active.openCommandBuffers > 0) return false;
        const uint64_t gt = wait ? retireTicket() : sealTicket();
        const uint64_t ct = compLast;
        if (wait) {
            waitGfx(gt);
            waitComp(ct);
        } else {
            if (gt > 0 && !gfxComplete(gt)) return false;
            if (ct > 0 && !compComplete(ct)) return false;
        }
        if (!faults.omit_reclaim_wait_submitted) {
            if (gt > 0) waitGfxSubmitted(gt);
            if (ct > 0) waitCompSubmitted(ct);
        }
        releaseRetired(true, faults);
        const bool activeInUse = faults.omit_active_slot_guard_in_reclaim
                                     ? false
                                     : (active.used || active.computeUsed);
        for (auto& s : slots) {
            if (&s == &active && activeInUse) continue;
            checkDestroyDeferred(s.deferred, "reclaimCompleted(slot)");
            s.deferred.clear();
        }
        if (!activeInUse) {
            checkDestroyDeferred(pending, "reclaimCompleted(pending)");
            pending.clear();
        }
        for (auto& s : slots) {
            if (&s == &active && activeInUse) continue;
            s.ticket = gt;
            s.computeTicket = ct;
            recycle(s, faults);
        }
        return true;
    }

    void shutdown(const FramesFaults& faults) {
        waitComp(compLast);
        if (!faults.omit_shutdown_drain) waitCompSubmitted(compLast);
        waitGfx(retireTicket());
        if (!faults.omit_shutdown_drain) waitGfxSubmitted(gfxLast);
        hookArmed = false;
        for (auto& s : slots) s.cpuBorrowedSliceAlive = false;
        checkDestroyDeferred(pending, "shutdown(pending)");
        pending.clear();
        releaseRetired(true, faults);
        spareComputePools = 0;
        for (auto& s : slots) {
            checkDestroyDeferred(s.deferred, "shutdown(slot)");
            s.deferred.clear();
            if (gfxCompleted < s.gfxPoolMinTicket || gfxSubmitted < s.gfxPoolMinTicket ||
                compCompleted < s.compPoolMinTicket || compSubmitted < s.compPoolMinTicket) {
                fail("shutdown: destroyed command pool while still in driver/GPU");
            }
            s.used = false;
            s.computeUsed = false;
        }
    }
};

struct ModelCheckOutcome {
    bool safe = true;
    uint64_t statesVisited = 0;
    uint64_t shutdownVerified = 0;
    std::string violation;
    std::vector<std::string> trace;
};

inline ModelCheckOutcome exploreVulkanFramesModel(const FramesFaults& faults, int maxDepth = 5) {
    ModelCheckOutcome out;
    std::vector<std::string> curTrace;

    auto dfs = [&](auto& self, const SimVulkanFramesState& st, int depth) -> bool {
        ++out.statesVisited;
        if (st.violated) {
            out.safe = false;
            out.violation = st.violation;
            out.trace = curTrace;
            return false;
        }
        {
            SimVulkanFramesState shut = st;
            shut.shutdown(faults);
            if (shut.violated) {
                out.safe = false;
                out.violation = shut.violation;
                out.trace = curTrace;
                out.trace.push_back("shutdown");
                return false;
            }
            if (shut.destroyedCount != shut.nextResId - 1 || !shut.retired.empty() || shut.spareComputePools != 0) {
                out.safe = false;
                out.violation = "shutdown leaked deferred resources or retired/spare compute pools";
                out.trace = curTrace;
                out.trace.push_back("shutdown");
                return false;
            }
            ++out.shutdownVerified;
        }
        if (depth >= maxDepth) return true;

        auto step = [&](const char* label, auto fn) -> bool {
            SimVulkanFramesState next = st;
            fn(next);
            curTrace.emplace_back(label);
            const bool ok = self(self, next, depth + 1);
            curTrace.pop_back();
            return ok;
        };

        if (!step("beginFrame", [&](auto& s) { s.beginFrame(faults); })) return false;
        if (!step("submitGraphics+defer", [&](auto& s) { s.submitGraphics(faults); s.deferResource(); })) return false;
        if (!step("submitCompute+defer", [&](auto& s) { s.submitCompute(faults); s.deferResource(); })) return false;
        if (!step("allocUpload", [&](auto& s) { s.allocUploadOnly(faults); })) return false;
        if (!step("deferOnly", [&](auto& s) { s.deferResource(); })) return false;
        if (!step("present", [&](auto& s) { s.present(); })) return false;
        if (st.serial > 0) {
            if (!step("openCmd", [&](auto& s) { s.openCmd(faults); })) return false;
            if (!step("reclaimCompleted(false)", [&](auto& s) { s.reclaimCompleted(false, faults); })) return false;
            if (!step("reclaimCompleted(true)", [&](auto& s) { s.reclaimCompleted(true, faults); })) return false;
        }
        if (!st.hookArmed && st.serial > 0) {
            if (!step("armHook", [&](auto& s) { s.hookArmed = true; })) return false;
        }
        if (st.gfxCompleted < st.gfxLast) {
            if (!step("gpuCompleteGfx", [&](auto& s) { ++s.gfxCompleted; })) return false;
        }
        if (st.gfxSubmitted < st.gfxLast) {
            if (!step("threadSubmitGfxDone", [&](auto& s) { ++s.gfxSubmitted; })) return false;
        }
        if (st.compCompleted < st.compLast) {
            if (!step("gpuCompleteComp", [&](auto& s) { ++s.compCompleted; })) return false;
        }
        if (st.compSubmitted < st.compLast) {
            if (!step("threadSubmitCompDone", [&](auto& s) { ++s.compSubmitted; })) return false;
        }
        return true;
    };

    SimVulkanFramesState init{};
    dfs(dfs, init, 0);
    return out;
}

// Genuine bounded-retirement liveness check for idle-frame deferral (non-tautological):
// An idle frame that calls defer() followed by beginFrame() + GPU completion + beginFrame()
// MUST retire the deferred resource rather than starving it indefinitely.
inline bool checkIdleDeferralProgressLiveness(const FramesFaults& faults) {
    SimVulkanFramesState s;
    s.beginFrame(faults);          // Frame 1 (slot 1)
    s.submitGraphics(faults);      // gfxLast = 1 (still in-flight!)
    s.beginFrame(faults);          // Frame 2 (slot 0): slot 1 ticket=1 in-flight; slot 0 unused
    s.deferResource();             // Deferred on idle frame 2 (slot 0 used=false, pending non-empty)
    s.beginFrame(faults);          // MUST close frame 2 (cannot short-circuit with pending non-empty!)
    s.gfxCompleted = s.gfxLast;
    s.gfxSubmitted = s.gfxLast;
    s.beginFrame(faults);          // Recycles slot 0 -> MUST retire the deferred resource!
    return !s.violated && s.destroyedCount == 1;
}

// ============================================================================
// Model 2: VulkanSwapchain + VulkanQueue + VulkanFrames (vulkan_swapchain.cpp)
// ============================================================================

struct SwapchainFaults {
    bool omit_wait_present_idle_on_retire = false;
    bool omit_acquire_slot_wait = false;
    bool omit_acquire_wait_submitted = false;
    bool omit_abandon_ticket = false;
    bool omit_abandon_zero_recreate_sem = false;
    bool omit_wait_presented_on_acquire = false;
    bool omit_cleanup_retired_swapchains = false;
};

struct RetiredSwapchain {
    uint64_t id = 0;
    uint64_t requiredGfxTicket = 0;
    uint64_t requiredPresentGen = 0;
    bool destroyed = false;
};

template <size_t AcquireSlots = 4>
struct SimSwapchainState {
    static constexpr size_t kAcquireSlots = AcquireSlots;
    static constexpr size_t kImages = 3;

    // Queue state (including submitted vs completed driver race!)
    uint64_t gfxLast = 0;
    uint64_t gfxSubmitted = 0;
    uint64_t gfxCompleted = 0;
    bool presentedSince = false;
    uint64_t presentsQueued = 0;
    uint64_t presentsDone = 0;
    uint64_t presentGpuDone = 0;

    // Swapchain state
    uint64_t nextSwapchainId = 1;
    bool needsRecreate = false;
    bool acquired = false;
    uint32_t acquiredImage = 0;
    size_t acquireCursor = 0;
    std::array<uint64_t, kAcquireSlots> acquireSlotTicket{};     // Protocol-tracked ticket
    std::array<uint64_t, kAcquireSlots> acquireSlotTrueTicket{}; // Ground-truth GPU dependency
    std::array<bool, kAcquireSlots> acquireSemSignaled{};        // Ground-truth binary semaphore signaled bit
    std::array<uint64_t, kImages> imagePresentOp{};              // Ground-truth present op using image's semaphore

    // Frame deferral for retired swapchains (2 slots in flight, faithfully tracking slotUsed)
    uint64_t serial = 0;
    uint64_t slotTicket[2] = {0, 0};
    bool slotUsed[2] = {false, false};
    std::vector<RetiredSwapchain> allRetired;      // Ground-truth registry (tracks idempotent destruction)
    std::vector<size_t> pendingRetiredIdx;         // Indices into allRetired deferred in VulkanFrames::pending_
    std::vector<size_t> slotRetiredIdx[2];         // Indices into allRetired in VulkanFrames::slots_[i].deferred

    bool violated = false;
    std::string violation;

    void fail(const std::string& msg) {
        if (!violated) {
            violated = true;
            violation = msg;
        }
    }

    void waitGfx(uint64_t t) {
        if (t == 0) return;
        if (t > gfxLast) {
            gfxLast = t;
            presentedSince = false;
        }
        gfxCompleted = std::max(gfxCompleted, t);
    }

    void waitGfxSubmitted(uint64_t t) {
        if (t == 0 || t > gfxLast) return;
        gfxSubmitted = std::max(gfxSubmitted, t);
    }

    void waitPresented() {
        presentsDone = presentsQueued;
    }

    void waitPresentIdle() {
        presentsDone = presentsQueued;
        presentGpuDone = presentsQueued;
    }

    void destroyRetiredIndices(std::vector<size_t>& indices, const char* where) {
        for (size_t idx : indices) {
            RetiredSwapchain& r = allRetired[idx];
            if (r.destroyed) continue;
            if (gfxCompleted < r.requiredGfxTicket) {
                fail(std::string(where) + ": destroyed retired swapchain before graphics ticket finished");
            }
            if (presentGpuDone < r.requiredPresentGen) {
                fail(std::string(where) + ": destroyed retired swapchain present semaphores while present queue still using them");
            }
            r.destroyed = true;
        }
        indices.clear();
    }

    void retireSwapchainObjects(const SwapchainFaults& faults) {
        RetiredSwapchain r;
        r.id = nextSwapchainId++;
        r.requiredGfxTicket = gfxLast;
        r.requiredPresentGen = presentsQueued;
        if (!faults.omit_wait_present_idle_on_retire) {
            waitPresentIdle();
        }
        const size_t idx = allRetired.size();
        allRetired.push_back(r);
        pendingRetiredIdx.push_back(idx);
        imagePresentOp.fill(0);
        needsRecreate = false;
    }

    void beginFrame() {
        if (serial > 0) {
            const uint32_t closing = static_cast<uint32_t>(serial % 2);
            if (presentedSince) {
                ++gfxLast;
                presentedSince = false;
            }
            slotTicket[closing] = gfxLast;
            for (size_t idx : pendingRetiredIdx) {
                allRetired[idx].requiredGfxTicket = std::max(allRetired[idx].requiredGfxTicket, slotTicket[closing]);
                slotRetiredIdx[closing].push_back(idx);
            }
            pendingRetiredIdx.clear();
        }
        ++serial;
        const uint32_t cur = static_cast<uint32_t>(serial % 2);
        waitGfx(slotTicket[cur]);
        waitGfxSubmitted(slotTicket[cur]);
        destroyRetiredIndices(slotRetiredIdx[cur], "beginFrame(recycle)");
        slotUsed[cur] = false;
    }

    void acquire(const SwapchainFaults& faults) {
        if (acquired) return;
        if (!faults.omit_wait_presented_on_acquire) {
            waitPresented();
        }
        if (presentsDone < presentsQueued) {
            fail("acquire: touched swapchain on host while vkQueuePresentKHR still queued on queue thread");
        }
        if (needsRecreate) {
            retireSwapchainObjects(faults);
        }
        acquireCursor = (acquireCursor + 1) % kAcquireSlots;
        if (!faults.omit_acquire_slot_wait) {
            waitGfx(acquireSlotTicket[acquireCursor]);
        }
        if (!faults.omit_acquire_wait_submitted) {
            waitGfxSubmitted(acquireSlotTicket[acquireCursor]);
        }
        if (gfxCompleted < acquireSlotTrueTicket[acquireCursor]) {
            fail("acquire: reused acquire binary semaphore before previous submission waiting on it completed");
        }
        if (gfxSubmitted < acquireSlotTrueTicket[acquireCursor]) {
            fail("acquire: touched acquire binary semaphore while vkQueueSubmit still in driver");
        }
        if (acquireSemSignaled[acquireCursor]) {
            fail("acquire: reused still-signaled binary semaphore (VUID-vkAcquireNextImageKHR-semaphore-01779)");
        }
        // Acquire picks an image whose previous present completed (compositor returns free image)
        const uint32_t nextImg = static_cast<uint32_t>((acquiredImage + 1) % kImages);
        presentGpuDone = std::max(presentGpuDone, imagePresentOp[nextImg]);
        acquiredImage = nextImg;
        acquireSemSignaled[acquireCursor] = true;
        acquired = true;
    }

    void submitAndPresent() {
        if (!acquired) return;
        if (serial == 0) beginFrame();
        const uint32_t cur = static_cast<uint32_t>(serial % 2);
        slotUsed[cur] = true;
        if (presentGpuDone < imagePresentOp[acquiredImage]) {
            fail("submitAndPresent: signaled presentSemaphore[img] while previous present still waits on it");
        }
        const uint64_t t = ++gfxLast;
        presentedSince = false;
        acquireSemSignaled[acquireCursor] = false;  // consumed by submission wait
        acquireSlotTicket[acquireCursor] = t;
        acquireSlotTrueTicket[acquireCursor] = t;
        ++presentsQueued;
        imagePresentOp[acquiredImage] = presentsQueued;
        presentedSince = true;
        acquired = false;
    }

    // Abandon with a consuming wait submission (ticket > 0) OR without one (ticket == 0, C2!)
    void abandonAcquire(bool submitConsumingWait, const SwapchainFaults& faults) {
        if (!acquired) return;
        if (submitConsumingWait) {
            if (serial == 0) beginFrame();
            const uint32_t cur = static_cast<uint32_t>(serial % 2);
            slotUsed[cur] = true;
            const uint64_t t = ++gfxLast;
            presentedSince = false;
            acquireSemSignaled[acquireCursor] = false;
            acquireSlotTrueTicket[acquireCursor] = t;
            if (!faults.omit_abandon_ticket) {
                acquireSlotTicket[acquireCursor] = t;
            }
        } else {
            // ticket == 0: caller had no consuming submission.
            if (!faults.omit_abandon_zero_recreate_sem) {
                // Production C2 fix: submit an empty wait batch to consume the
                // signaled binary semaphore and record its ticket for reuse sync.
                if (serial == 0) beginFrame();
                const uint32_t cur = static_cast<uint32_t>(serial % 2);
                slotUsed[cur] = true;
                const uint64_t t = ++gfxLast;
                presentedSince = false;
                acquireSemSignaled[acquireCursor] = false;
                acquireSlotTicket[acquireCursor] = t;
                acquireSlotTrueTicket[acquireCursor] = t;
            } else {
                acquireSlotTicket[acquireCursor] = 0;
                // acquireSemSignaled[acquireCursor] remains true -> caught on wraparound!
            }
        }
        needsRecreate = true;
        acquired = false;
    }

    // Faithfully mirrors VulkanSwapchain::cleanup() + VulkanFrames::reclaimCompleted(true)!
    void cleanup(const SwapchainFaults& faults) {
        waitGfxSubmitted(gfxLast);
        waitPresentIdle();
        waitGfx(gfxLast + (presentedSince ? 1 : 0));
        waitGfxSubmitted(gfxLast);

        // Faithful VulkanFrames::reclaimCompleted(true): skips active slot & pending_ when slotUsed!
        if (serial > 0) {
            const uint32_t cur = static_cast<uint32_t>(serial % 2);
            const bool activeInUse = slotUsed[cur];
            for (int i = 0; i < 2; ++i) {
                if (static_cast<uint32_t>(i) == cur && activeInUse) continue;
                destroyRetiredIndices(slotRetiredIdx[i], "cleanup(reclaimCompleted)");
            }
            if (!activeInUse) {
                destroyRetiredIndices(pendingRetiredIdx, "cleanup(reclaimCompleted)");
            }
        }

        // Production C1 fix: explicitly destroy any remaining retired swapchains tracked by
        // VulkanSwapchain::retiredSwapchains_ BEFORE vkDestroySurfaceKHR!
        if (!faults.omit_cleanup_retired_swapchains) {
            for (auto& r : allRetired) {
                if (r.destroyed) continue;
                if (gfxCompleted < r.requiredGfxTicket || presentGpuDone < r.requiredPresentGen) {
                    fail("cleanup: destroyed retired swapchain while GPU/present still active");
                }
                r.destroyed = true;
            }
        }

        // Ground-truth Vulkan spec invariant VUID-vkDestroySurfaceKHR-surface-01266:
        // EVERY VkSwapchainKHR created for this surface MUST be destroyed before vkDestroySurfaceKHR!
        for (const auto& r : allRetired) {
            if (!r.destroyed) {
                fail("cleanup: vkDestroySurfaceKHR called with live retired VkSwapchainKHR (VUID-vkDestroySurfaceKHR-surface-01266)");
            }
        }
    }
};

template <size_t AcquireSlots = 4>
inline ModelCheckOutcome exploreVulkanSwapchainModel(const SwapchainFaults& faults, int maxDepth = 7) {
    ModelCheckOutcome out;
    std::vector<std::string> curTrace;

    auto dfs = [&](auto& self, const SimSwapchainState<AcquireSlots>& st, int depth) -> bool {
        ++out.statesVisited;
        if (st.violated) {
            out.safe = false;
            out.violation = st.violation;
            out.trace = curTrace;
            return false;
        }
        {
            SimSwapchainState<AcquireSlots> shut = st;
            shut.cleanup(faults);
            if (shut.violated) {
                out.safe = false;
                out.violation = shut.violation;
                out.trace = curTrace;
                out.trace.push_back("cleanup");
                return false;
            }
            ++out.shutdownVerified;
        }
        if (depth >= maxDepth) return true;

        auto step = [&](const char* label, auto fn) -> bool {
            SimSwapchainState<AcquireSlots> next = st;
            fn(next);
            curTrace.emplace_back(label);
            const bool ok = self(self, next, depth + 1);
            curTrace.pop_back();
            return ok;
        };

        if (!step("beginFrame", [](auto& s) { s.beginFrame(); })) return false;
        if (!st.acquired) {
            if (!step("acquire", [&](auto& s) { s.acquire(faults); })) return false;
        } else {
            if (!step("submitAndPresent", [](auto& s) { s.submitAndPresent(); })) return false;
            if (!step("abandonAcquire(t>0)", [&](auto& s) { s.abandonAcquire(true, faults); })) return false;
            if (!step("abandonAcquire(0)", [&](auto& s) { s.abandonAcquire(false, faults); })) return false;
        }
        if (!st.needsRecreate) {
            if (!step("markOutOfDate", [](auto& s) { s.needsRecreate = true; })) return false;
        }
        if (st.gfxCompleted < st.gfxLast) {
            if (!step("gpuCompleteGfx", [](auto& s) { ++s.gfxCompleted; })) return false;
        }
        if (st.gfxSubmitted < st.gfxLast) {
            if (!step("threadSubmitGfxDone", [](auto& s) { ++s.gfxSubmitted; })) return false;
        }
        if (st.presentsDone < st.presentsQueued) {
            if (!step("presentThreadDone", [](auto& s) { ++s.presentsDone; })) return false;
        }
        return true;
    };

    SimSwapchainState<AcquireSlots> init{};
    dfs(dfs, init, 0);
    return out;
}

}  // namespace bro::vulkan_model
