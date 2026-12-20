#pragma once

// What the two splat passes (pass_gaussian_splat.h, pass_opaque_splat.h) share.

#include "scene/nodes/gaussian_splat_node.h"
#include "render/vulkan_compute.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>

namespace bro::scene::vk {

inline constexpr VkDeviceSize kSplatRowBytes = GaussianSplatNode::kRowFloats * sizeof(float);

/// Whether the node's splats are drawn as a surface (PassOpaqueSplat) or
/// blended (PassGaussianSplat): as it asks, where the device can.
inline bool drawnOpaque(const SceneVkDevice& device, const GaussianSplatNode& node) {
    return node.opaque() && device.context().computeFeatures().bufferInt64Atomics &&
           device.context().computeFeatures().shaderInt64;
}

/// The splats drawn of a node: what its buffer holds, to `most`.
inline uint32_t drawnSplats(const GaussianSplatNode& node, uint32_t most) {
    size_t n = node.splatCount();
    if (const auto& bound = node.externalSplatBuffer())
        n = bound->buffer() ? std::min<size_t>(n, static_cast<size_t>(bound->size() / kSplatRowBytes)) : 0;
    return static_cast<uint32_t>(std::min<size_t>(n, most));
}

}  // namespace bro::scene::vk
