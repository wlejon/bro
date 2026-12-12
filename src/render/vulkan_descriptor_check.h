#pragma once

// Every buffer descriptor the engine writes is checked against the device's
// range limits. A storage or uniform binding wider than
// maxStorageBufferRange / maxUniformBufferRange is out of spec: a shader's
// runtime array length then comes back wrong, and its bounds-checked reads
// read zeros, with no other sign. A VK_WHOLE_SIZE binding is resolved
// against the buffer's size, recorded when it was created.
//
// Such a binding logs an error once per buffer (its size, offset, and the
// limit) and is clamped to the limit, so the descriptor stays valid and a
// shader sees the reachable part.
//
// A storage binding's limit is at most kStorageLengthRange, whatever the
// device says: an RTX 4090 (driver 616.368, maxStorageBufferRange 4 GB)
// answers OpArrayLength of a binding past 2 GiB with about 0, so every
// bounds-checked read of it (an app hook's) reads zeros, at any index
// (scratch test: a checked hook reading 100 MB into a 2.5 GB binding).

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::render {

/// The widest storage binding whose runtime length a shader can trust.
constexpr VkDeviceSize kStorageLengthRange = (VkDeviceSize(1) << 31) - 16;

/// The device's limits, set once when the device is chosen.
void descriptorCheckSetLimits(VkDeviceSize maxStorageRange, VkDeviceSize maxUniformRange);

/// A buffer of `size` bytes now exists.
void descriptorCheckNoteBuffer(VkBuffer buffer, VkDeviceSize size);
/// vkCreateBuffer, noting the buffer's size: the engine's one way to make a buffer.
VkResult createBufferNoted(VkDevice device, const VkBufferCreateInfo& info, VkBuffer& buffer);
/// The buffer is gone.
void descriptorCheckForgetBuffer(VkBuffer buffer);

/// Checks (and clamps) the buffer writes among `writes`, then updates the sets.
/// The engine's one path to vkUpdateDescriptorSets.
void updateDescriptorSetsChecked(VkDevice device, uint32_t count, const VkWriteDescriptorSet* writes);

} // namespace bro::render
