#pragma once

#include "util/yuv_to_rgb.h"

#include <cstdint>
#include <vector>

namespace bro::util {

/// A video's picture held by the GPU that decoded it (render/device_planes.h),
/// for whoever passes one on without knowing of the device.
class DevicePicture {
public:
    virtual ~DevicePicture() = default;
    int width() const { return width_; }
    int height() const { return height_; }
    const YuvColour& colour() const { return colour_; }
    /// Its samples, brought back to the CPU: Y at full size, then U and V at half
    /// (rounded up), rows packed. Waits for the GPU. Empty when the device is gone.
    virtual std::vector<uint8_t> read() const = 0;

protected:
    int width_ = 0, height_ = 0;
    YuvColour colour_;
};

} // namespace bro::util
