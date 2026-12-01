#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

class SkPixmap;

namespace bro::render {

/// Copy a `width` x `height` block of 32-bit pixels between buffers with their
/// own row strides, swapping the R and B bytes when `swapRB` (RGBA <-> BGRA).
void copyPixels32(void* dst, size_t dstStride, const void* src, size_t srcStride,
                  uint32_t width, uint32_t height, bool swapRB);

/// `pixels` RGBA16F pixels holding BT.2100 PQ (an HDR scene output or
/// target: VulkanPresenter::setHdr) carried to RGBA8 sRGB, SDR white at 203
/// nits, what is brighter clipped: what an SDR reader of an HDR image sees.
void pqHalfToRgba8(uint8_t* dst, const void* src, size_t pixels);

/// A tightly packed RGBA8 copy of an 8-bit RGBA or BGRA pixmap (empty for any
/// other color type).
std::vector<uint8_t> pixmapToRgba(const SkPixmap& pixmap);

} // namespace bro::render
