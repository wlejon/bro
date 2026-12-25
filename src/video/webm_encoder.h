#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace bro::video {

// Video encoder into WebM or MP4. Single video track, RGBA in, file out. The
// video is VP9 encoded in software (libvpx), AV1 encoded in hardware through
// brovideo (Media Foundation on Windows, VA-API on Linux; there is no software
// AV1 encoder, so AV1 is refused where neither has one), or H.264 by the
// system's encoder, in MP4, with AAC beside it: what every player takes.
//
// Frames are encoded in submission order with a monotonically increasing
// timestamp derived from (frameIndex / fps), on the encoder's own thread:
// addFrameRGBA copies the frame and returns (waiting only while a few
// frames are already queued), so a renderer's next frame overlaps this
// one's encode. Forced keyframes happen at the configured interval; the
// encoder may insert additional keyframes if its rate-control logic decides
// one is needed.
class WebmEncoder {
public:
    enum class Quality {
        Realtime,  // VPX_DL_REALTIME — lowest latency, lowest quality/bitrate
        Good,      // VPX_DL_GOOD_QUALITY — balanced default
        Best,      // VPX_DL_BEST_QUALITY — slowest, smallest file at target bitrate
    };

    enum class Codec {
        VP9,  // libvpx, on the CPU
        AV1,  // a hardware encoder (brovideo), constant bitrate; quality and threads do not apply
        H264, // the system's encoder (brovideo), hardware first; MP4 only, otherwise as AV1
    };
    enum class Sound { Opus, AAC };   // AAC (broaudio's encoder): MP4 only

    struct Config {
        Codec codec = Codec::VP9;
        int width  = 0;
        int height = 0;
        int fpsNum = 30;
        int fpsDen = 1;
        // 0 = auto: ~width*height*fps*0.07 bits/pixel/frame, capped to 8000;
        // for H.264 0.12, capped to 24000.
        int targetBitrateKbps = 0;
        int keyframeIntervalSec = 2;
        Quality quality = Quality::Good;
        // libvpx's threads; 0 = the machine's cores, up to 16.
        int threads = 0;

        // How far a player has to turn the picture clockwise to show it the
        // right way up: 0, 90, 180 or 270. The pixels are written as they are
        // given; this is metadata, so a portrait clip encoded from landscape
        // frames stays landscape in the file and is presented portrait. 0
        // writes no Projection element at all, which is why every file this
        // encoder wrote before is byte-for-byte what it was.
        int rotationDegrees = 0;

        // HDR10 (Codec::AV1 only): a 10-bit stream with BT.2020 primaries
        // and matrix and the PQ transfer, said in the track's Colour
        // element (with the mastering display a PQ grade assumes: BT.2020
        // primaries, D65, 1000 nits). Its frames are P010 (addFrameYuv);
        // addFrameRGBA refuses them, as 8-bit sRGB is not what it encodes.
        bool hdr = false;

        // Audio. 0 = no audio track. Opus only accepts 8/12/16/24/48 kHz, AAC
        // its own rates, 44.1 kHz among them.
        Sound sound = Sound::Opus;
        int audioSampleRate = 0;
        int audioChannels   = 2;
        int audioBitrateKbps = 96;

        // Of a file named .mp4, .m4v, .m4a or .mov, which is MP4 with the same
        // tracks in it: whether its header comes first (it is put there at
        // the end), and whether it is written in fragments instead, which
        // needs no end to be played as far as it goes.
        bool fastStart = true;
        bool fragmented = false;
    };

    // Open a file for writing: WebM, or MP4 by its name. Returns null on init failure (codec
    // refused config, file open failed, etc) and writes a human-readable
    // reason into *err if provided.
    static std::unique_ptr<WebmEncoder> create(const std::string& path,
                                               const Config& cfg,
                                               std::string* err = nullptr);

    virtual ~WebmEncoder() = default;

    // Push one RGBA frame. `srcStride` may be 0 to use width*4.
    // Width/height of `rgba` must match the configured size. The frame is
    // copied, so `rgba` may be reused on return. Returns false on an encode
    // error, an earlier frame's included (it is found on the encoder's
    // thread); call lastError() for details.
    virtual bool addFrameRGBA(const uint8_t* rgba, int srcStride) = 0;

    // The system's encoder (Codec::AV1, H264) also takes what it encodes, so a
    // frame converted on the GPU skips the CPU conversion: NV12 (BT.709
    // limited range: Y rows then interleaved CbCr rows, `width` bytes each),
    // or with `hdr` P010 (BT.2020 PQ limited range, the same layout in
    // 16-bit samples holding 10 bits high, `width` * 2 bytes a row).
    virtual bool takesYuv() const = 0;
    virtual bool addFrameYuv(const uint8_t* yuv) = 0;

    // Push interleaved float PCM. `frameCount` is samples per channel.
    // Channel count must match Config::audioChannels. Samples are buffered
    // and encoded in 20 ms Opus packets; trailing partial chunks are
    // zero-padded inside finish(). No-op if no audio track was configured.
    virtual bool addAudioFramesPCM(const float* interleaved, int frameCount) = 0;

    // Flush remaining frames out of the encoder, write the file's index,
    // close the file. Safe to call multiple times; subsequent calls no-op.
    // Destructor calls finish() if still open.
    virtual bool finish() = 0;

    virtual const std::string& lastError() const = 0;
    virtual int framesWritten() const = 0;

    // What encodes the video, e.g. "libvpx vp9 (software)" or the hardware
    // encoder's own account ("mediafoundation av1, NVIDIA ..."); empty for a
    // sound-only file.
    virtual std::string backend() const = 0;
};

} // namespace bro::video
