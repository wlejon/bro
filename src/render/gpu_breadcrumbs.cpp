#include "render/gpu_breadcrumbs.h"

#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "util/log.h"

#include <atomic>
#include <cstdio>

namespace bro::render {
namespace {

constexpr uint32_t kRing = 4096;   // crumbs remembered: a few frames of passes

struct Crumb {
    std::atomic<const char*> name{nullptr};
    std::atomic<uint64_t> frame{0};
    std::atomic<uint32_t> seq{0};
};

struct State {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    volatile uint32_t* words = nullptr;   // [0] the last begun, [1] the last finished
    PFN_vkCmdWriteBufferMarkerAMD write = nullptr;
    std::atomic<uint32_t> next{1};
    Crumb ring[kRing];
};

State& state() {
    static State* s = new State();   // (never destroyed: a hang report may run during exit)
    return *s;
}

std::atomic<bool> g_live{false};

} // namespace

void gpuBreadcrumbsInit(VulkanContext& ctx, bool bufferMarkers) {
    if (!bufferMarkers) return;
    State& s = state();
    s.write = reinterpret_cast<PFN_vkCmdWriteBufferMarkerAMD>(
        vkGetDeviceProcAddr(ctx.device(), "vkCmdWriteBufferMarkerAMD"));
    if (!s.write) return;
    // Host memory, so the words outlive a lost device.
    if (!ctx.createBuffer(64, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, s.buffer,
                          s.memory)) {
        LOG_WARN("GpuBreadcrumbs: no marker buffer; a GPU hang will not say which pass");
        return;
    }
    void* mapped = nullptr;
    if (vkMapMemory(ctx.device(), s.memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        LOG_WARN("GpuBreadcrumbs: the marker buffer would not map; a GPU hang will not say which pass");
        vkDestroyBuffer(ctx.device(), s.buffer, nullptr);
        vkFreeMemory(ctx.device(), s.memory, nullptr);
        s.buffer = VK_NULL_HANDLE;
        s.memory = VK_NULL_HANDLE;
        return;
    }
    s.words = static_cast<volatile uint32_t*>(mapped);
    s.words[0] = 0;
    s.words[1] = 0;
    g_live.store(true, std::memory_order_release);
}

void gpuBreadcrumbsShutdown(VulkanContext& ctx) {
    State& s = state();
    if (!g_live.exchange(false)) return;
    s.words = nullptr;
    vkUnmapMemory(ctx.device(), s.memory);
    vkDestroyBuffer(ctx.device(), s.buffer, nullptr);
    vkFreeMemory(ctx.device(), s.memory, nullptr);
    s.buffer = VK_NULL_HANDLE;
    s.memory = VK_NULL_HANDLE;
}

uint32_t gpuCrumbBegin(VkCommandBuffer cmd, const char* name, uint64_t frame) {
    beginGpuLabel(cmd, name);
    if (!g_live.load(std::memory_order_acquire)) return 0;
    State& s = state();
    uint32_t seq = s.next.fetch_add(1, std::memory_order_relaxed);
    if (seq == 0) seq = s.next.fetch_add(1, std::memory_order_relaxed);   // (0 is "none")
    Crumb& c = s.ring[seq % kRing];
    c.name.store(name, std::memory_order_relaxed);
    c.frame.store(frame, std::memory_order_relaxed);
    c.seq.store(seq, std::memory_order_release);
    s.write(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s.buffer, 0, seq);
    return seq;
}

void gpuCrumbEnd(VkCommandBuffer cmd, uint32_t crumb) {
    endGpuLabel(cmd);
    if (crumb == 0 || !g_live.load(std::memory_order_acquire)) return;
    State& s = state();
    s.write(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.buffer, 4, crumb);
}

std::string gpuBreadcrumbsWhere() {
    if (!g_live.load(std::memory_order_acquire)) return "";
    State& s = state();
    const uint32_t begun = s.words[0], done = s.words[1];
    if (begun == 0) return "the GPU had begun no scene pass";
    auto describe = [&](uint32_t seq) -> std::string {
        const Crumb& c = s.ring[seq % kRing];
        if (c.seq.load(std::memory_order_acquire) != seq) return "an unremembered pass";
        char buf[160];
        std::snprintf(buf, sizeof buf, "'%s' of frame %llu", c.name.load(std::memory_order_relaxed),
                      static_cast<unsigned long long>(c.frame.load(std::memory_order_relaxed)));
        return buf;
    };
    if (done >= begun)
        return "the GPU had finished every scene pass it began (the last " + describe(done) +
               "): what it was stuck in was not a scene pass";
    // Passes overlap (a later one begins before an earlier one ends): the
    // one stuck is the first unfinished, the one after the last finished.
    std::string out = "the GPU was stuck in scene pass " + describe(done + 1) + " (the last it finished: " +
                      (done ? describe(done) : std::string("none"));
    if (begun > done + 1) out += "; it had begun as far as " + describe(begun);
    return out + ")";
}

} // namespace bro::render
