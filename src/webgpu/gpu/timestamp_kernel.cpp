#include "webgpu/gpu/timestamp_kernel.h"

#include "render/vulkan_context.h"

namespace bro::webgpu {

namespace {

constexpr uint32_t kGroup = 64;

struct StampPush {
    int32_t count;
    uint32_t period;   // nanoseconds a tick, 16 fraction bits
    int32_t pad0, pad1;
};

// (The product is split so that it does not overflow before the ticks do.)
constexpr const char* kSource = R"(
struct StampPush {
    count: i32,
    period: u32,
    pad0: i32,
    pad1: i32,
}

@binding(0, 0) var stamps: buffer<u64>;

@compute @workgroup_size(64, 1, 1)
fn stamps_to_ns(u: StampPush) {
    let i = global_id().x;
    if (i >= u.count) {
        return;
    }
    let t = stamps[i];
    let p = u64(u.period);
    stamps[i] = (t >> 16u64) * p + (((t & 65535u64) * p) >> 16u64);
}
)";

} // namespace

TimestampKernel::TimestampKernel(render::VulkanContext& context)
    : kernel_(context, kSource, "webgpu_timestamps.bk", "stamps_to_ns", sizeof(StampPush)),
      period_(context.deviceProperties().limits.timestampPeriod) {}

bool TimestampKernel::record(VkCommandBuffer cmd, VkBuffer buffer, uint64_t offset, uint32_t count) {
    const StampPush push{static_cast<int32_t>(count), static_cast<uint32_t>(period_ * 65536.0), 0, 0};
    return kernel_.record(cmd, {buffer, offset, uint64_t{count} * 8}, &push, (count + kGroup - 1) / kGroup);
}

} // namespace bro::webgpu
