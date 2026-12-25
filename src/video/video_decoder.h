#pragma once

#include "video/media_packet.h"
#include "video/media_source.h"
#include "util/device_picture.h"
#include "util/yuv_to_rgb.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::video {

// Decoded video frame in I420 (YUV 4:2:0) planar layout. Y/U/V planes may
// have independent strides; buffers are shared so frames can be enqueued
// across threads without copying.
//
// I420 is the native output of libvpx (and dav1d). Converting to RGB on
// the CPU is wasted work — the render path will sample YUV in a shader.
struct VideoFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    TimeNs pts = 0;

    // Plane pointers are stable for the lifetime of `storage`.
    const uint8_t* y = nullptr;
    const uint8_t* u = nullptr;
    const uint8_t* v = nullptr;
    int strideY = 0;
    int strideU = 0;
    int strideV = 0;

    // What the samples mean, and how many bits they are of (more than eight:
    // two bytes each). Strides are in bytes.
    util::YuvColour colour;

    // Owning buffer. libvpx owns its own output buffer internally, so in
    // practice this stays empty when frames are consumed synchronously
    // before the next decode call. Callers that hand frames to another
    // thread must copy into `storage` and repoint the plane pointers.
    std::shared_ptr<std::vector<uint8_t>> storage;

    // From a decoder asked to keepOnDevice(): the picture on the GPU, and no planes.
    std::shared_ptr<const util::DevicePicture> device;
};

class VideoDecoder {
public:
    virtual ~VideoDecoder() = default;

    // Push one compressed packet. Returns false on hard decode error;
    // soft errors (missing reference frames after packet loss) should
    // be swallowed internally and signaled via needsKeyframe().
    virtual bool decode(const MediaPacket& pkt) = 0;

    // Pull the next decoded frame. May be called multiple times after a
    // single decode() if the codec emits more than one frame per packet.
    virtual bool nextFrame(VideoFrame& out) = 0;

    // Drop all buffered state after the source has jumped. Codecs that
    // reorder frames (H.264/HEVC/AV1 with B-frames) hold several frames in
    // flight, and replaying those across a seek emits pictures from the old
    // position with timestamps from the new one. VP8/VP9 don't reorder, which
    // is why the built-in path never needed this.
    virtual void flush() {}

    // No more packets are coming. Reordering codecs hold finished pictures
    // back — an HEVC decoder can be sitting on sixteen of them — and without
    // being told the stream has ended they wait forever for a packet that
    // decides the order. After this, nextFrame() keeps returning true until
    // that buffer is empty. Nothing else changes: decode() after a flush()
    // starts a fresh stream, which is what a seek away from the end does.
    //
    // Cost of not calling it: the tail of every reordered file is invisible.
    // VP8/VP9 don't reorder, which is why the built-in path never needed it.
    virtual void drain() {}

    // Signal to the encoder peer that a keyframe is needed to recover
    // from unreferenced frames after a loss burst.
    virtual bool needsKeyframe() const { return false; }

    // Pictures made on the GPU may be handed out there (VideoFrame::device),
    // for whoever draws them. Without this every frame has its planes.
    virtual void keepOnDevice(bool keep) { (void)keep; }
};

// VP8/VP9 decoder via libvpx. Picks the codec iface from the first packet
// fed in (or the codec passed at open()). lowLatency=true configures the
// decoder to skip reorder buffering — required for calling, fine for file.
std::unique_ptr<VideoDecoder> createVpxDecoder(Codec codec, bool lowLatency, const PictureColour& container = {});

/// What a frame's samples mean, by its stream, by its container where that is
/// silent, and by its size where both are (BT.709 from 720 lines up, as every
/// player has it).
util::YuvColour yuvColourOf(PictureColour said, const PictureColour& container, int width, int height, int depth);

/// The colour planes a decoder made: at half the size across and down (4:2:0),
/// across only (4:2:2), or at the picture's own (4:4:4). No planes: grey.
struct PlanarChroma {
    const uint8_t* u = nullptr;
    const uint8_t* v = nullptr;
    int stride = 0;       // bytes, both planes'
    bool halfWide = true;
    bool halfHigh = true;
};

/// Give `out` (its size set) those planes at 4:2:0: as they are, or halved
/// into `into`, each sample the mean of those it covers.
void setChroma420(VideoFrame& out, const PlanarChroma& from, int depth, std::vector<uint8_t>& into);

/// AV1, by dav1d. Null when it cannot start.
std::unique_ptr<VideoDecoder> createAv1Decoder(const PictureColour& container);
/// The same for a call: no picture waits for a later packet.
std::unique_ptr<VideoDecoder> createCallAv1Decoder();

/// What decodes a file's track on this machine: for VP9 and AV1 the GPU where it
/// takes the stream (hw/hardware_decoder.h), else libvpx and dav1d; libvpx for
/// VP8; for H.264 and H.265 the GPU, or macOS there. Null when nothing
/// here does. A container's backend gives the track's codecPrivate as the file has it (avcC, hvcC).
std::unique_ptr<VideoDecoder> createVideoDecoder(const TrackInfo& track);

} // namespace bro::video
