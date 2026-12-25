#include "webgpu/gpu/indirect_kernel.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"

#include <cstring>
#include <vector>

namespace bro::webgpu {

namespace {

constexpr uint32_t kGroup = 64;

struct CheckPush {
    int32_t count;
    int32_t pad0, pad1, pad2;
};

// A check is eight words: the arguments (3 to 5), then at 5 its kind and at 6 the most.
constexpr uint32_t kWordsAt = 5;
constexpr const char* kSource = R"(
struct CheckPush {
    count: i32,
    pad0: i32,
    pad1: i32,
    pad2: i32,
}

@binding(0, 0) var words: buffer<u32>;

@compute @workgroup_size(64, 1, 1)
fn check_indirect(u: CheckPush) {
    let i = global_id().x;
    if (i >= u.count) {
        return;
    }
    let at = i * 8;
    let w0 = words[at];
    let w1 = words[at + 1];
    let w2 = words[at + 2];
    let kind = words[at + 5];
    let most = words[at + 6];
    var bad = false;
    if (kind == 0u) {
        bad = w0 > most || w1 > most || w2 > most;
    } else {
        var instance = words[at + 3];
        if ((kind & 2u) != 0u) {
            instance = words[at + 4];
            bad = w0 > most || w2 > most - w0;
        }
        if ((kind & 4u) == 0u && instance != 0u) {
            bad = true;
        }
    }
    if (bad) {
        words[at] = 0u;
        words[at + 1] = 0u;
        words[at + 2] = 0u;
        words[at + 3] = 0u;
        words[at + 4] = 0u;
    }
}
)";

} // namespace

IndirectKernel::IndirectKernel(render::VulkanContext& context)
    : context_(context), kernel_(context, kSource, "webgpu_indirect.bk", "check_indirect", sizeof(CheckPush)) {}

VkBuffer IndirectKernel::record(VkCommandBuffer cmd, std::span<const Check> checks) {
    const uint64_t bytes = checks.size() * kStride;
    constexpr uint64_t kSaid = 2 * sizeof(uint32_t);
    const render::UploadSlice said = context_.frames().allocUpload(checks.size() * kSaid, 4);
    if (!said) return VK_NULL_HANDLE;
    VkBuffer out = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint64_t alloc = 0;
    void* mapped = nullptr;
    if (!context_.createBuffer(bytes,
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                   VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out, memory, offset, alloc, mapped))
        return VK_NULL_HANDLE;
    context_.frames().defer([context = &context_, out, alloc] { context->destroyBuffer(out, alloc); });

    std::vector<VkBufferCopy> kinds;
    kinds.reserve(checks.size());
    auto* words = static_cast<uint8_t*>(said.mapped);
    for (size_t i = 0; i < checks.size(); ++i) {
        const Check& c = checks[i];
        const uint32_t pair[2] = {c.kind, c.most};
        std::memcpy(words + i * kSaid, pair, sizeof(pair));
        kinds.push_back({said.offset + i * kSaid, i * kStride + kWordsAt * sizeof(uint32_t), kSaid});
        const uint64_t size = c.kind == Dispatch ? 12 : (c.kind & 2u) ? 20 : 16;
        const VkBufferCopy arguments{c.offset, i * kStride, size};
        vkCmdCopyBuffer(cmd, c.buffer, out, 1, &arguments);
    }
    vkCmdCopyBuffer(cmd, said.buffer, out, static_cast<uint32_t>(kinds.size()), kinds.data());
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    const CheckPush push{static_cast<int32_t>(checks.size()), 0, 0, 0};
    if (!kernel_.record(cmd, {out, 0, bytes}, &push, (static_cast<uint32_t>(checks.size()) + kGroup - 1) / kGroup))
        return VK_NULL_HANDLE;
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    return out;
}

} // namespace bro::webgpu
