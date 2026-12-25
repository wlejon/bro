#pragma once

#include "video/media_writer.h"
#include "video/webm_encoder.h"

#include <broaudio/codec/aac_encoder.h>
#include <brovideo/encoder.h>

#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <vpx/vpx_image.h>

#include <opus/opus.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bro::video::detail {

class WebmEncoderImpl final : public WebmEncoder {
public:
    WebmEncoderImpl() = default;
    ~WebmEncoderImpl() override { finish(); }

    bool open(const std::string& path, const Config& cfg, std::string* err);

    bool addFrameRGBA(const uint8_t* rgba, int srcStride) override;
    bool takesYuv() const override { return hwInited_; }
    bool addFrameYuv(const uint8_t* yuv) override;
    bool addAudioFramesPCM(const float* interleaved, int frameCount) override;
    bool finish() override;

    const std::string& lastError() const override { return lastErr_; }
    int framesWritten() const override { return framesWritten_; }
    std::string backend() const override { return backend_; }

private:
    void setErr(const std::string& s) { lastErr_ = s; }

    // Frame queuing and the file (webm_encoder.cpp).
    bool queueFrame(const uint8_t* src, int srcStride, size_t row, int rows);
    WriterTrack videoTrack() const;
    void enqueuePacket(uint64_t pts_ns, uint32_t trackId, bool isKey,
                       const uint8_t* buf, size_t len,
                       int64_t discardPaddingNs = 0);
    // Sorts what is pending and writes that no later than `until`.
    void writePending(int64_t until);

    // Codec initialization, encoding & flushing (webm_encoder_codec.cpp).
    bool initVideoCodec(std::string* err);
    bool initHardwareCodec(std::string* err);
    bool initAudioTrack();
    bool initAacTrack();
    void enqueueAac(const std::vector<std::vector<uint8_t>>& packets, int over);
    bool hasSound() const { return opusEnc_ || aacEnc_; }
    void encodeLoop();
    bool encodeHardware(const std::vector<uint8_t>& rgba, std::string& e);
    bool drainPackets();
    bool encodeOpusFrame(const float* pcm, int frameSize, int64_t discardPaddingNs = 0);
    bool flushVideoCodec();
    bool flushAudioCodec();

    // False when this file has no video track at all.
    bool hasVideo_ = true;

    Config cfg_{};
    // End of the latest packet on any track, in ns — the file's true duration.
    uint64_t streamEndNs_ = 0;
    int deadline_ = VPX_DL_GOOD_QUALITY;
    vpx_codec_ctx_t codec_{};
    vpx_image_t image_{};
    bool codecInited_ = false;
    bool imgInited_ = false;

    // AV1 and H.264: the system's encoder. The track's CodecPrivate is of its first keyframe.
    std::unique_ptr<brovideo::Encoder> hw_;
    bool hwInited_ = false;
    bool described_ = false;
    std::string backend_;

    std::vector<WriterTrack> writerTracks_;
    std::unique_ptr<MediaWriter> writer_;
    bool writerOpen_ = false;
    static constexpr uint32_t videoTrackId_ = 1;
    static constexpr uint32_t audioTrackId_ = 2;

    OpusEncoder* opusEnc_ = nullptr;
    std::unique_ptr<broaudio::AacEncoder> aacEnc_;
    int audioPreSkip48k_ = 0;           // encoder lookahead, in 48 kHz samples
    int audioFrameSize_ = 0;            // samples per channel per Opus packet
    int64_t audioFramesEncoded_ = 0;    // running PTS in input samples
    std::vector<float> audioPcmBuf_;    // interleaved staging for partial fills
    std::vector<uint8_t> audioOutBuf_;

    // A file's packets lie in the order of their times, and pictures and sound
    // are made out of step: they wait here until the other track has come as far.
    std::vector<MediaPacket> pending_;
    std::mutex packetMutex_;
    bool hasVideoWatermark_ = false;
    bool hasAudioWatermark_ = false;
    uint64_t videoWatermarkNs_ = 0;
    uint64_t audioWatermarkNs_ = 0;

    // The encoder's thread and the frames queued for it (spare_: buffers it
    // is done with, reused).
    std::thread worker_;
    std::mutex queueMutex_;
    std::condition_variable queueReady_, queueSpace_;
    std::deque<std::vector<uint8_t>> queue_;
    std::vector<std::vector<uint8_t>> spare_;
    bool stopWorker_ = false;
    bool encodeFailed_ = false;
    std::string encodeErr_;

    uint64_t frameIndex_ = 0;   // the encoder thread's while it runs
    int framesWritten_ = 0;
    bool finished_ = false;
    std::string lastErr_;
};

} // namespace bro::video::detail
