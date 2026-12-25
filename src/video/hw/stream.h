#pragma once

// A stream decoded by the device: its headers read, its references kept, and
// its pictures in the order they are shown.

#include "render/device_planes.h"
#include "video/hw/device.h"
#include "video/media_source.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <span>

namespace bro::video::hw {

struct ShownPicture {
    std::shared_ptr<render::DevicePlanes> picture;
    TimeNs pts = 0;
};

class Stream {
public:
    virtual ~Stream() = default;
    /// One packet, a whole picture shown; its picture goes to `showing`, which
    /// may be before the device has made it. False: the device does not take the
    /// stream, and this is of no more use. (A frame made from ones that are not
    /// there, as after a jump, is passed over.)
    virtual bool decode(std::span<const uint8_t> packet, TimeNs pts) = 0;
    /// The stream goes on elsewhere, at a key frame.
    virtual void flush() = 0;
    /// Frames were passed over, and none can be made until a key frame.
    virtual bool needsKeyframe() const = 0;

    std::deque<ShownPicture> showing;
};

/// `configuration`: the container's av1C, or nothing. Null where the headers
/// Vulkan came with know nothing of the codec.
std::unique_ptr<Stream> createAv1Stream(const Device& device, std::span<const uint8_t> configuration, const PictureColour& container);
std::unique_ptr<Stream> createVp9Stream(const Device& device, const PictureColour& container);

} // namespace bro::video::hw
