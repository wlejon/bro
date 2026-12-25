#pragma once

#include "util/yuv_to_rgb.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::video {

/// How a picture held in memory is laid out: WebCodecs' VideoPixelFormat, the
/// ones bro keeps frames in. The colours of the RGB ones are not multiplied by
/// alpha. The planar YUV ones have more than eight bits where the picture's
/// colour does.
enum class PictureFormat : uint8_t { I420, I420A, NV12, RGBA, RGBX, BGRA, BGRX, I422, I422A, I444, I444A };

/// A picture that does not change, shared by whoever shows, copies or encodes it.
struct Picture {
    PictureFormat format = PictureFormat::RGBA;
    int width = 0, height = 0;
    util::YuvColour colour;       // of the YUV formats; over eight bits, a sample is two bytes
    std::vector<uint8_t> bytes;   // the planes, one after another, rows packed
};
using PictureRef = std::shared_ptr<const Picture>;

struct PicturePlane {
    size_t offset = 0;
    int rowBytes = 0, rows = 0;
    int sampleBytes = 1;              // of one step across
    int acrossShift = 0, downShift = 0;   // how far the plane is halved
};

/// The planes of `format` at this size (up to four); how many there are.
int picturePlanes(PictureFormat format, int width, int height, PicturePlane out[4], int depth = 8);
size_t pictureBytes(PictureFormat format, int width, int height, int depth = 8);
bool pictureIsRgb(PictureFormat format);
bool pictureHasAlpha(PictureFormat format);

/// BT.709, 16 to 235: what the encoders are given and say they were given.
util::YuvColour encodedColour();

/// The picture as packed RGBA8, straight alpha.
std::vector<uint8_t> pictureRgba(const Picture& picture);

/// Three planes in `bytes` for an encoder of 4:2:0. The chroma planes are half
/// the size, rounded up.
struct EncoderPlanes {
    std::vector<uint8_t> bytes;
    int width = 0, height = 0;
    int strideY = 0, strideC = 0;
    const uint8_t* y() const { return bytes.data(); }
    const uint8_t* u() const { return bytes.data() + uAt; }
    const uint8_t* v() const { return bytes.data() + vAt; }
    size_t uAt = 0, vAt = 0;
};

/// The picture at `width` x `height` in encodedColour(), over black where it
/// can be seen through. False when either has no size.
bool encoderPlanes(const Picture& picture, int width, int height, EncoderPlanes& out);

} // namespace bro::video
