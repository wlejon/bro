#include "video/webm_encoder.h"

#include "video/av1_obu.h"
#include "video/rgba_to_yuv.h"

#if BRO_VIDEO_HAS_BROVIDEO
#include <brovideo/encoder.h>
#endif

#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <vpx/vpx_image.h>

#include <opus/opus.h>

#include <mkvmuxer/mkvmuxer.h>
#include <mkvmuxer/mkvwriter.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <cfloat>
#include <cstdint>
#include <vector>

#if defined(_WIN32)
// The Colour and MasteringMetadata constructors (inline) read these, and
// vcpkg's webm.dll exports no data; defined here with libwebm's own values
// (mkvmuxer.cc). Elsewhere libwebm is static and defines them.
const float mkvmuxer::MasteringMetadata::kValueNotPresent = FLT_MAX;
const uint64_t mkvmuxer::Colour::kValueNotPresent = UINT64_MAX;
#endif

namespace bro::video {

namespace {

unsigned int autoBitrateKbps(int width, int height, int fpsNum, int fpsDen) {
    // ~0.07 bits per pixel per frame is a reasonable VP9 visually-lossless
    // floor for synthetic / pixel-art content. We're encoding from RGBA in
    // a sprite/screen-recording context, not natural video, so we err on
    // the side of preserving sharp edges. Cap at 8 Mbit/s so an unconfigured
    // 4K capture doesn't produce a 50 MB/s file by accident.
    const double bps = double(width) * height *
                       (double(fpsNum) / std::max(1, fpsDen)) * 0.07;
    unsigned int kbps = static_cast<unsigned int>(bps / 1000.0);
    if (kbps < 200) kbps = 200;
    if (kbps > 8000) kbps = 8000;
    return kbps;
}

// Opus accepts only these input rates.
bool isOpusSampleRate(int sr) {
    return sr == 8000 || sr == 12000 || sr == 16000 || sr == 24000 || sr == 48000;
}

// Build a minimal RFC 7845 OpusHead identification header for codec_private.
// 19 bytes, channel mapping family 0 (mono / stereo).
std::vector<uint8_t> makeOpusHead(int channels, int inputSampleRate, int preSkip48k) {
    std::vector<uint8_t> h(19, 0);
    std::memcpy(h.data(), "OpusHead", 8);
    h[8]  = 1;                                              // version
    h[9]  = static_cast<uint8_t>(channels);
    h[10] = static_cast<uint8_t>(preSkip48k & 0xff);        // pre-skip LE
    h[11] = static_cast<uint8_t>((preSkip48k >> 8) & 0xff);
    h[12] = static_cast<uint8_t>(inputSampleRate & 0xff);   // input rate LE
    h[13] = static_cast<uint8_t>((inputSampleRate >> 8) & 0xff);
    h[14] = static_cast<uint8_t>((inputSampleRate >> 16) & 0xff);
    h[15] = static_cast<uint8_t>((inputSampleRate >> 24) & 0xff);
    // h[16..17]: output gain = 0; h[18]: channel mapping family = 0
    return h;
}

// Frames copied and waiting for the encoding thread. A caller that runs
// ahead of the encoder waits on the oldest; at 1080p this is about 33 MB.
constexpr size_t kQueuedFrames = 4;

// libvpx's threads: the machine's cores, up to 16 (VP9 spreads a frame over
// its tile columns and, with row-MT, their superblock rows; past 16 it gains
// nothing at these sizes).
unsigned int defaultThreads() {
    const unsigned int n = std::thread::hardware_concurrency();
    return std::clamp(n, 1u, 16u);
}

// VP9 tile columns (log2), each at least 256 px wide as the format requires,
// at most 64 of them: the units the threads share a frame by.
int tileColumnsLog2(int width) {
    int log2 = 0;
    while (log2 < 6 && (width >> (log2 + 1)) >= 256) ++log2;
    return log2;
}

int qualityToDeadline(WebmEncoder::Quality q) {
    switch (q) {
        case WebmEncoder::Quality::Realtime: return VPX_DL_REALTIME;
        case WebmEncoder::Quality::Best:     return VPX_DL_BEST_QUALITY;
        case WebmEncoder::Quality::Good:
        default:                             return VPX_DL_GOOD_QUALITY;
    }
}

class WebmEncoderImpl final : public WebmEncoder {
public:
    WebmEncoderImpl() = default;
    ~WebmEncoderImpl() override { finish(); }

    bool open(const std::string& path, const Config& cfg, std::string* err) {
        cfg_ = cfg;
        // No size at all, with an audio rate, is a sound-only file: a legal
        // WebM with an Opus track and no video track in it. Any other missing
        // dimension is still the mistake it always was.
        hasVideo_ = !(cfg_.width == 0 && cfg_.height == 0 &&
                      cfg_.audioSampleRate > 0);
        if (hasVideo_ && (cfg_.width <= 0 || cfg_.height <= 0 ||
                          (cfg_.width  & 1) || (cfg_.height & 1))) {
            setErr("width/height must be positive and even "
                   "(omit both, with audioSampleRate set, for a sound-only file)");
            if (err) *err = lastErr_;
            return false;
        }
        // Each frame is converted into a YUV plane set sized width*height up
        // front; past 16384 a side that is gigabytes per frame, not a video.
        if (hasVideo_ && (cfg_.width > 16384 || cfg_.height > 16384)) {
            setErr("width/height must be at most 16384");
            if (err) *err = lastErr_;
            return false;
        }
        if (cfg_.fpsNum <= 0 || cfg_.fpsDen <= 0) {
            setErr("fps numerator and denominator must be positive");
            if (err) *err = lastErr_;
            return false;
        }
        if (cfg_.keyframeIntervalSec <= 0) cfg_.keyframeIntervalSec = 2;
        if (cfg_.targetBitrateKbps <= 0) {
            cfg_.targetBitrateKbps = static_cast<int>(
                autoBitrateKbps(cfg_.width, cfg_.height, cfg_.fpsNum, cfg_.fpsDen));
        }
        deadline_ = qualityToDeadline(cfg_.quality);
        if (cfg_.hdr && (!hasVideo_ || cfg_.codec != Codec::AV1)) {
            setErr("HDR is encoded as AV1 (codec 'av1')");
            if (err) *err = lastErr_;
            return false;
        }

        if (hasVideo_ && !(cfg_.codec == Codec::AV1 ? initHardwareCodec(err) : initVideoCodec(err))) return false;

        auto abortOpen = [&] {
            if (imgInited_) {
                vpx_img_free(&image_);
                imgInited_ = false;
            }
            if (codecInited_) {
                vpx_codec_destroy(&codec_);
                codecInited_ = false;
            }
#if BRO_VIDEO_HAS_BROVIDEO
            hw_.reset();
#endif
            hwInited_ = false;
            if (opusEnc_) {
                opus_encoder_destroy(opusEnc_);
                opusEnc_ = nullptr;
            }
            if (writerOpen_) {
                writer_.Close();
                writerOpen_ = false;
            }
            finished_ = true;
            if (err) *err = lastErr_;
            return false;
        };

        // ---- WebM muxer ----
        if (!writer_.Open(path.c_str())) {
            setErr("MkvWriter::Open failed: " + path);
            return abortOpen();
        }
        writerOpen_ = true;

        if (!segment_.Init(&writer_)) {
            setErr("Segment::Init failed");
            return abortOpen();
        }
        segment_.set_mode(mkvmuxer::Segment::kFile);
        segment_.OutputCues(true);
        auto* info = segment_.GetSegmentInfo();
        info->set_writing_app("bro");

        if (hasVideo_ && !addVideoTrack(err)) return abortOpen();

        // ---- Optional Opus audio track ----
        if (cfg_.audioSampleRate > 0) {
            if (!isOpusSampleRate(cfg_.audioSampleRate)) {
                setErr("audioSampleRate must be 8000, 12000, 16000, 24000, or 48000");
                return abortOpen();
            }
            if (cfg_.audioChannels < 1 || cfg_.audioChannels > 2) {
                setErr("audioChannels must be 1 or 2");
                return abortOpen();
            }
            int oerr = 0;
            opusEnc_ = opus_encoder_create(cfg_.audioSampleRate,
                                           cfg_.audioChannels,
                                           OPUS_APPLICATION_AUDIO, &oerr);
            if (!opusEnc_ || oerr != OPUS_OK) {
                setErr(std::string("opus_encoder_create failed: ") +
                       opus_strerror(oerr));
                return abortOpen();
            }
            opus_encoder_ctl(opusEnc_, OPUS_SET_BITRATE(
                cfg_.audioBitrateKbps * 1000));
            opus_encoder_ctl(opusEnc_, OPUS_SET_VBR(1));

            // Pre-skip = encoder lookahead, expressed at 48 kHz.
            opus_int32 lookahead = 0;
            opus_encoder_ctl(opusEnc_, OPUS_GET_LOOKAHEAD(&lookahead));
            const int preSkip48k = static_cast<int>(
                static_cast<int64_t>(lookahead) * 48000 / cfg_.audioSampleRate);
            audioPreSkip48k_ = preSkip48k;

            audioTrackId_ = segment_.AddAudioTrack(cfg_.audioSampleRate,
                                                   cfg_.audioChannels, 0);
            if (audioTrackId_ == 0) {
                setErr("AddAudioTrack failed");
                return abortOpen();
            }
            auto* atrack = static_cast<mkvmuxer::AudioTrack*>(
                segment_.GetTrackByNumber(audioTrackId_));
            if (!atrack) {
                setErr("GetTrackByNumber(audio) returned null");
                return abortOpen();
            }
            atrack->set_codec_id("A_OPUS");
            auto opusHead = makeOpusHead(cfg_.audioChannels,
                                         cfg_.audioSampleRate, preSkip48k);
            atrack->SetCodecPrivate(opusHead.data(),
                                    static_cast<int>(opusHead.size()));
            // codec_delay (pre-skip in nanoseconds at 48 kHz) and
            // seek_pre_roll (Opus standard: 80 ms) help decoders prime.
            atrack->set_codec_delay(static_cast<uint64_t>(
                static_cast<int64_t>(preSkip48k) * 1'000'000'000LL / 48000));
            atrack->set_seek_pre_roll(80'000'000ULL);

            // Frame size: 20 ms Opus packets — best size/latency tradeoff.
            audioFrameSize_ = cfg_.audioSampleRate / 50;
            audioPcmBuf_.reserve(static_cast<size_t>(audioFrameSize_) *
                                 cfg_.audioChannels);
            audioOutBuf_.resize(4000);  // libopus max recommended packet size
        }

        return true;
    }

    bool addFrameRGBA(const uint8_t* rgba, int srcStride) override {
        if (!hasVideo_) {
            setErr("this encoder has no video track: it was opened with no size");
            return false;
        }
        if (!(codecInited_ || hwInited_) || !writerOpen_) {
            setErr("encoder not open");
            return false;
        }
        if (!rgba) {
            setErr("null rgba pointer");
            return false;
        }
        if (cfg_.hdr) {
            setErr("an HDR encoder takes P010 frames (addFrameYuv), not 8-bit RGBA");
            return false;
        }
        if (finished_) {
            setErr("addFrameRGBA after finish");
            return false;
        }
        if (srcStride <= 0) srcStride = cfg_.width * 4;
        return queueFrame(rgba, srcStride, static_cast<size_t>(cfg_.width) * 4, cfg_.height);
    }

    bool takesYuv() const override { return hwInited_; }

    bool addFrameYuv(const uint8_t* yuv) override {
        if (!hwInited_ || !writerOpen_) {
            setErr("NV12 / P010 frames are the hardware encoder's (codec 'av1')");
            return false;
        }
        if (!yuv) {
            setErr("null frame pointer");
            return false;
        }
        if (finished_) {
            setErr("addFrameYuv after finish");
            return false;
        }
        // Y rows then CbCr rows, all `width` samples: one run of rows.
        const size_t row = static_cast<size_t>(cfg_.width) * (cfg_.hdr ? 2 : 1);
        return queueFrame(yuv, static_cast<int>(row), row, cfg_.height + cfg_.height / 2);
    }

private:
    // The frame is copied and encoded on the encoder's thread, so the caller
    // goes on to its next frame (a renderer keeps its GPU busy rather than
    // idling through the encode). An encode that failed says so at the next
    // frame or at finish(). Its size says its format: width x height x 4 is
    // RGBA, x 1.5 NV12, x 3 P010.
    bool queueFrame(const uint8_t* src, int srcStride, size_t row, int rows) {
        std::vector<uint8_t> frame;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueSpace_.wait(lock, [&] { return queue_.size() < kQueuedFrames || encodeFailed_; });
            if (encodeFailed_) {
                setErr(encodeErr_);
                return false;
            }
            if (!spare_.empty()) {
                frame = std::move(spare_.back());
                spare_.pop_back();
            }
        }
        frame.resize(row * static_cast<size_t>(rows));
        if (static_cast<size_t>(srcStride) == row) {
            std::memcpy(frame.data(), src, frame.size());
        } else {
            for (int y = 0; y < rows; ++y)
                std::memcpy(frame.data() + row * static_cast<size_t>(y),
                            src + static_cast<size_t>(srcStride) * static_cast<size_t>(y), row);
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            queue_.push_back(std::move(frame));
        }
        queueReady_.notify_one();
        if (!worker_.joinable()) worker_ = std::thread([this] { encodeLoop(); });
        return true;
    }

public:
    bool addAudioFramesPCM(const float* interleaved, int frameCount) override {
        if (!opusEnc_) return true;  // no audio track configured — silent no-op
        if (finished_) {
            setErr("addAudioFramesPCM after finish");
            return false;
        }
        if (!interleaved || frameCount <= 0) return true;

        const int ch = cfg_.audioChannels;
        const size_t total = static_cast<size_t>(frameCount) * ch;
        size_t consumed = 0;
        while (consumed < total) {
            const size_t want = static_cast<size_t>(audioFrameSize_) * ch
                              - audioPcmBuf_.size();
            const size_t take = std::min(want, total - consumed);
            audioPcmBuf_.insert(audioPcmBuf_.end(),
                                interleaved + consumed,
                                interleaved + consumed + take);
            consumed += take;
            if (audioPcmBuf_.size() ==
                static_cast<size_t>(audioFrameSize_) * ch) {
                if (!encodeOpusFrame(audioPcmBuf_.data(), audioFrameSize_)) {
                    return false;
                }
                audioPcmBuf_.clear();
            }
        }
        return true;
    }

    bool finish() override {
        if (finished_) return true;
        finished_ = true;

        bool ok = true;
        // The frames still queued are encoded before the encoder is flushed.
        if (worker_.joinable()) {
            {
                std::lock_guard<std::mutex> lock(queueMutex_);
                stopWorker_ = true;
            }
            queueReady_.notify_one();
            worker_.join();
            if (encodeFailed_) {
                setErr(encodeErr_);
                ok = false;
            }
        }
        if (codecInited_ && ok) {
            // Flush: feed null images until no more packets emerge.
            while (true) {
                if (vpx_codec_encode(&codec_, nullptr,
                                     static_cast<vpx_codec_pts_t>(frameIndex_), 1,
                                     0, deadline_) != VPX_CODEC_OK) {
                    setErr("vpx_codec_encode flush failed");
                    ok = false;
                    break;
                }
                bool gotAny = drainPackets();
                if (!gotAny) break;
                ++frameIndex_;
            }
        }

        // Drain any partial Opus frame, zero-padded up to a full packet. Tag
        // the block with DiscardPadding so the decoder drops the trailing
        // silence and the track ends at the intended sample count. The amount
        // to discard is the zero fill MINUS the encoder pre-skip: the decoder
        // only emits (fed - preSkip) samples, so the last preSkip samples of
        // real audio are still in the pipeline and the tail is already that
        // much shorter. Computed in the Opus 48 kHz output domain, clamped ≥ 0.
        if (opusEnc_ && !audioPcmBuf_.empty()) {
            const int ch = cfg_.audioChannels;
            const int validPerCh = static_cast<int>(audioPcmBuf_.size() / ch);
            const int padPerCh = audioFrameSize_ - validPerCh;   // zero-filled tail
            audioPcmBuf_.resize(static_cast<size_t>(audioFrameSize_) * ch, 0.0f);
            const int64_t padPer48k =
                static_cast<int64_t>(padPerCh) * 48000 / cfg_.audioSampleRate;
            int64_t discard48k = padPer48k - audioPreSkip48k_;
            if (discard48k < 0) discard48k = 0;
            const int64_t discardNs = discard48k * 1'000'000'000LL / 48000;
            if (!encodeOpusFrame(audioPcmBuf_.data(), audioFrameSize_, discardNs))
                ok = false;
            audioPcmBuf_.clear();
        }

        if (writerOpen_) {
            // An AV1 track's CodecPrivate (av1C) is read from the first
            // keyframe's sequence header: set before the first block is muxed,
            // which writes the track header.
            if (hwInited_ && ok && framesQueuedHw_ > 0) {
                auto* track = static_cast<mkvmuxer::VideoTrack*>(segment_.GetTrackByNumber(videoTrackId_));
                if (av1Private_.empty() || !track ||
                    !track->SetCodecPrivate(av1Private_.data(), av1Private_.size())) {
                    setErr("AV1: no sequence header in the first keyframe for the track's CodecPrivate");
                    ok = false;
                }
            }
            if (ok && !flushPending()) ok = false;
            // Declare the real duration. Left to itself, libwebm computes the
            // segment Duration from the last block's TIMESTAMP, which is where
            // the final frame starts, not where it ends — a 5-frame 5 fps clip
            // came out 0.8s instead of 1.0s and a looping player dropped the
            // last frame. Segment::set_duration overrides that computation;
            // the value is in timecode-scale units (ns per tick, 1 ms default).
            if (streamEndNs_ > 0) {
                const uint64_t scale = segment_.GetSegmentInfo()->timecode_scale();
                if (scale > 0)
                    segment_.set_duration(static_cast<double>(streamEndNs_) /
                                          static_cast<double>(scale));
            }
            if (!segment_.Finalize()) {
                setErr("Segment::Finalize failed");
                ok = false;
            }
            writer_.Close();
            writerOpen_ = false;
        }
        if (imgInited_) {
            vpx_img_free(&image_);
            imgInited_ = false;
        }
        if (codecInited_) {
            vpx_codec_destroy(&codec_);
            codecInited_ = false;
        }
        if (opusEnc_) {
            opus_encoder_destroy(opusEnc_);
            opusEnc_ = nullptr;
        }
#if BRO_VIDEO_HAS_BROVIDEO
        hw_.reset();
#endif
        hwInited_ = false;
        return ok;
    }

    const std::string& lastError() const override { return lastErr_; }
    int framesWritten() const override { return framesWritten_; }
    std::string backend() const override { return backend_; }

private:
    // The encoder's thread: each queued frame converted and encoded in turn,
    // until finish() asks it to stop and the queue is empty.
    void encodeLoop() {
        while (true) {
            std::vector<uint8_t> frame;
            {
                std::unique_lock<std::mutex> lock(queueMutex_);
                queueReady_.wait(lock, [&] { return !queue_.empty() || stopWorker_; });
                if (queue_.empty()) return;
                frame = std::move(queue_.front());
                queue_.pop_front();
            }
            if (hwInited_) {
                std::string e;
                const bool encoded = encodeHardware(frame, e);
                std::lock_guard<std::mutex> lock(queueMutex_);
                if (!encoded) {
                    encodeFailed_ = true;
                    encodeErr_ = e;
                    queue_.clear();
                }
                spare_.push_back(std::move(frame));
                queueSpace_.notify_one();
                if (!encoded) return;
                continue;
            }
            rgbaToI420(frame.data(), cfg_.width * 4, cfg_.width, cfg_.height,
                       image_.planes[VPX_PLANE_Y], image_.stride[VPX_PLANE_Y],
                       image_.planes[VPX_PLANE_U], image_.stride[VPX_PLANE_U],
                       image_.planes[VPX_PLANE_V], image_.stride[VPX_PLANE_V]);
            // Force a keyframe at the start so the file is decodable from
            // frame 0 even if the encoder's heuristic would have deferred it.
            const vpx_enc_frame_flags_t flags = (frameIndex_ == 0) ? VPX_EFLAG_FORCE_KF : 0;
            const bool encoded = vpx_codec_encode(&codec_, &image_, static_cast<vpx_codec_pts_t>(frameIndex_), 1,
                                                  flags, deadline_) == VPX_CODEC_OK;
            if (encoded) {
                ++frameIndex_;
                drainPackets();
            }
            {
                std::lock_guard<std::mutex> lock(queueMutex_);
                if (!encoded) {
                    encodeFailed_ = true;
                    encodeErr_ = std::string("vpx_codec_encode failed: ") +
                                 (vpx_codec_error_detail(&codec_) ? vpx_codec_error_detail(&codec_) : "");
                    queue_.clear();
                }
                spare_.push_back(std::move(frame));
            }
            queueSpace_.notify_one();
            if (!encoded) return;
        }
    }

    // AV1 in hardware: brovideo's encoder for this machine (no software
    // fallback: there is no software AV1 encoder here, and VP9 is the
    // software path). Its packets are temporal units of OBUs, one a frame.
    bool initHardwareCodec(std::string* err) {
#if BRO_VIDEO_HAS_BROVIDEO
        brovideo::EncoderConfig ec;
        ec.codec = brovideo::Codec::AV1;
        ec.color = cfg_.hdr ? brovideo::ColorSpace::Bt2100Pq : brovideo::ColorSpace::Bt709;
        ec.width = static_cast<uint32_t>(cfg_.width);
        ec.height = static_cast<uint32_t>(cfg_.height);
        ec.fps = static_cast<uint32_t>(std::max(1, (cfg_.fpsNum + cfg_.fpsDen / 2) / cfg_.fpsDen));
        ec.bitrate_kbps = static_cast<uint32_t>(cfg_.targetBitrateKbps);
        ec.allow_software = false;
        std::string e;
        hw_ = brovideo::create_encoder(ec, &e);
        if (!hw_) {
            setErr("no hardware AV1 encoder: " + e);
            if (err) *err = lastErr_;
            return false;
        }
        backend_ = hw_->info().description;
        if (backend_.empty()) backend_ = "hardware av1";
        hwInited_ = true;
        return true;
#else
        setErr("AV1 is encoded in hardware (brovideo), which this build does not have");
        if (err) *err = lastErr_;
        return false;
#endif
    }

    // One frame through the hardware encoder into a Block: its temporal
    // delimiter dropped, the first keyframe's sequence header kept for the
    // track's CodecPrivate.
    bool encodeHardware(const std::vector<uint8_t>& rgba, std::string& e) {
#if BRO_VIDEO_HAS_BROVIDEO
        const uint64_t ptsNs = frameIndex_ * static_cast<uint64_t>(cfg_.fpsDen) * 1'000'000'000ULL /
                               static_cast<uint64_t>(cfg_.fpsNum);
        brovideo::Frame f;
        f.width = static_cast<uint32_t>(cfg_.width);
        f.height = static_cast<uint32_t>(cfg_.height);
        // (Its size says which: addFrameYuv's frames are 1.5 bytes a pixel
        // (NV12) or 3 (P010), RGBA's 4.)
        const size_t px = static_cast<size_t>(cfg_.width) * cfg_.height;
        const bool nv12 = rgba.size() == px * 3 / 2;
        const bool p010 = rgba.size() == px * 3;
        f.cpu = rgba.data();
        f.cpu_stride = static_cast<uint32_t>(cfg_.width) * (nv12 ? 1 : p010 ? 2 : 4);
        f.cpu_format = nv12   ? brovideo::PixelFormat::NV12
                       : p010 ? brovideo::PixelFormat::P010
                              : brovideo::PixelFormat::RGBA8;
        f.pts_ns = static_cast<int64_t>(ptsNs);
        const uint64_t kfEvery = std::max<uint64_t>(1, static_cast<uint64_t>(cfg_.keyframeIntervalSec) *
                                                           static_cast<uint64_t>(cfg_.fpsNum) /
                                                           static_cast<uint64_t>(cfg_.fpsDen));
        brovideo::Packet pkt;
        std::string why;
        // (The frame stays ours until encode returns, so its release is nothing.)
        if (!hw_->encode(f, frameIndex_ % kfEvery == 0, [] {}, pkt, &why)) {
            e = "hardware AV1 encode failed: " + why;
            return false;
        }
        if (pkt.keyframe && av1Private_.empty()) av1Private_ = av1CodecPrivate(pkt.data);
        const std::vector<uint8_t> block = av1BlockFromTemporalUnit(pkt.data);
        if (block.empty()) {
            e = "hardware AV1 encode: a packet that is not OBUs";
            return false;
        }
        enqueuePacket(ptsNs, videoTrackId_, pkt.keyframe, block.data(), block.size());
        ++frameIndex_;
        ++framesQueuedHw_;
        return true;
#else
        (void)rgba;
        e = "no hardware encoder";
        return false;
#endif
    }

    // The video half of open(), lifted out so a sound-only file simply does
    // not run it. Everything below the muxer is shared.
    bool initVideoCodec(std::string* err) {
        backend_ = "libvpx vp9 (software)";
        // ---- libvpx encoder ----
        const auto* iface = vpx_codec_vp9_cx();
        vpx_codec_enc_cfg_t vc{};
        if (vpx_codec_enc_config_default(iface, &vc, 0) != VPX_CODEC_OK) {
            setErr("vpx_codec_enc_config_default failed");
            if (err) *err = lastErr_;
            return false;
        }
        vc.g_w = cfg_.width;
        vc.g_h = cfg_.height;
        vc.g_timebase.num = cfg_.fpsDen;
        vc.g_timebase.den = cfg_.fpsNum;
        vc.rc_target_bitrate = static_cast<unsigned int>(cfg_.targetBitrateKbps);
        vc.rc_end_usage = VPX_VBR;
        vc.kf_mode = VPX_KF_AUTO;
        vc.kf_max_dist = static_cast<unsigned int>(cfg_.keyframeIntervalSec) *
                         static_cast<unsigned int>(cfg_.fpsNum) /
                         static_cast<unsigned int>(cfg_.fpsDen);
        if (vc.kf_max_dist == 0) vc.kf_max_dist = 1;
        vc.kf_min_dist = 0;
        vc.g_threads = (cfg_.threads > 0) ? static_cast<unsigned int>(cfg_.threads) : defaultThreads();
        vc.g_pass = VPX_RC_ONE_PASS;
        vc.g_lag_in_frames = 0;       // no look-ahead — keeps encode synchronous
        vc.g_error_resilient = 0;

        if (vpx_codec_enc_init(&codec_, iface, &vc, 0) != VPX_CODEC_OK) {
            setErr(std::string("vpx_codec_enc_init failed: ") +
                   (vpx_codec_error_detail(&codec_) ? vpx_codec_error_detail(&codec_) : ""));
            if (err) *err = lastErr_;
            return false;
        }
        codecInited_ = true;

        // Realtime: cpu-used 7 (fastest); Good: 3; Best: 0. On 120 frames
        // of a 1080p planet flight with 16 threads, Good at 3 encodes 36 fps
        // where 1 did 18 (2.3 on one thread, the old default), 0.16 dB PSNR
        // under it; Realtime 161 fps, 0.42 dB under.
        const int cpuUsed =
            (cfg_.quality == Quality::Realtime) ? 7 :
            (cfg_.quality == Quality::Best)     ? 0 : 3;
        vpx_codec_control(&codec_, VP8E_SET_CPUUSED, cpuUsed);
        // Every preset spreads a frame over the threads: by tile columns,
        // and with row-MT by their rows of superblocks too.
        vpx_codec_control(&codec_, VP9E_SET_TILE_COLUMNS, tileColumnsLog2(cfg_.width));
        vpx_codec_control(&codec_, VP9E_SET_ROW_MT, 1);

        if (!vpx_img_alloc(&image_, VPX_IMG_FMT_I420, cfg_.width, cfg_.height, 1)) {
            setErr("vpx_img_alloc failed");
            if (err) *err = lastErr_;
            return false;
        }
        imgInited_ = true;
        return true;
    }

    bool addVideoTrack(std::string* err) {
        videoTrackId_ = segment_.AddVideoTrack(cfg_.width, cfg_.height, 1);
        if (videoTrackId_ == 0) {
            setErr("AddVideoTrack failed");
            if (err) *err = lastErr_;
            return false;
        }
        auto* track = static_cast<mkvmuxer::VideoTrack*>(
            segment_.GetTrackByNumber(videoTrackId_));
        if (!track) {
            setErr("GetTrackByNumber returned null");
            if (err) *err = lastErr_;
            return false;
        }
        // Hardcode the codec id literal — the static const char arrays in
        // mkvmuxer::Tracks aren't exported by the vcpkg unofficial-libwebm
        // build, so referencing kVp9CodecId fails to link.
        track->set_codec_id(cfg_.codec == Codec::AV1 ? "V_AV1" : "V_VP9");
        const double frameRate = double(cfg_.fpsNum) / double(cfg_.fpsDen);
        track->set_frame_rate(frameRate);
        // Rotation goes in the Video Projection element's pose roll — a
        // rectangular projection rolled about the forward vector, which is
        // what a sideways-recorded clip is. Written only when there is one, so
        // an ordinary file has no Projection element and is unchanged.
        const int rot = ((cfg_.rotationDegrees % 360) + 360) % 360;
        if (rot == 90 || rot == 180 || rot == 270) {
            mkvmuxer::Projection projection;
            projection.set_type(mkvmuxer::Projection::kRectangular);
            projection.set_pose_yaw(0.0f);
            projection.set_pose_pitch(0.0f);
            projection.set_pose_roll(static_cast<float>(rot));
            if (!track->SetProjection(projection)) {
                setErr("SetProjection failed");
                if (err) *err = lastErr_;
                return false;
            }
        }
        // HDR10: what a player needs to show the PQ signal as HDR (without
        // it, BT.709 is assumed and the picture plays washed out).
        if (cfg_.hdr) {
            mkvmuxer::Colour colour;
            colour.set_matrix_coefficients(9);         // BT.2020 non-constant luminance
            colour.set_bits_per_channel(10);
            colour.set_chroma_subsampling_horz(1);     // 4:2:0
            colour.set_chroma_subsampling_vert(1);
            colour.set_range(mkvmuxer::Colour::kBroadcastRange);
            colour.set_transfer_characteristics(16);   // SMPTE ST 2084 (PQ)
            colour.set_primaries(9);                   // BT.2020
            mkvmuxer::MasteringMetadata mastering;
            const mkvmuxer::PrimaryChromaticity r(0.708f, 0.292f), g(0.170f, 0.797f), b(0.131f, 0.046f),
                white(0.3127f, 0.3290f);
            mastering.SetChromaticity(&r, &g, &b, &white);
            mastering.set_luminance_max(1000.0f);
            mastering.set_luminance_min(0.0001f);
            if (!colour.SetMasteringMetadata(mastering) || !track->SetColour(colour)) {
                setErr("SetColour failed");
                if (err) *err = lastErr_;
                return false;
            }
        }
        // default_duration is in nanoseconds.
        track->set_default_duration(static_cast<uint64_t>(1.0e9 / frameRate));
        return true;
    }

    // False when this file has no video track at all.
    bool hasVideo_ = true;

    void setErr(const std::string& s) { lastErr_ = s; }

    // Pull all available packets from the encoder and mux them. Returns true
    // if at least one packet was consumed (used by the flush loop to know
    // whether to feed another null image).
    bool encodeOpusFrame(const float* pcm, int frameSize,
                         int64_t discardPaddingNs = 0) {
        const int n = opus_encode_float(opusEnc_, pcm, frameSize,
                                        audioOutBuf_.data(),
                                        static_cast<opus_int32>(audioOutBuf_.size()));
        if (n < 0) {
            setErr(std::string("opus_encode_float failed: ") + opus_strerror(n));
            return false;
        }
        if (n == 0) {
            audioFramesEncoded_ += frameSize;
            return true;
        }
        const uint64_t pts_ns =
            static_cast<uint64_t>(audioFramesEncoded_) * 1'000'000'000ULL /
            static_cast<uint64_t>(cfg_.audioSampleRate);
        enqueuePacket(pts_ns, audioTrackId_, /*isKey=*/true,
                      audioOutBuf_.data(), static_cast<size_t>(n), discardPaddingNs);
        audioFramesEncoded_ += frameSize;
        return true;
    }

    // libwebm requires globally monotonic timestamps, but interleaved video
    // and audio production naturally goes out of order (video PTS jumps by
    // 1/fps while audio PTS jumps by 20 ms). Buffer all packets and sort
    // before muxing during finish().
    struct PendingPacket {
        uint64_t pts_ns;
        uint64_t trackId;
        bool isKey;
        int64_t discardPaddingNs;
        std::vector<uint8_t> data;
    };
    void enqueuePacket(uint64_t pts_ns, uint64_t trackId, bool isKey,
                       const uint8_t* buf, size_t len,
                       int64_t discardPaddingNs = 0) {
        // (Video packets come from the encoder's thread, audio's from the
        // caller's.)
        std::lock_guard<std::mutex> lock(packetMutex_);
        PendingPacket p;
        p.pts_ns = pts_ns;
        p.trackId = trackId;
        p.isKey = isKey;
        p.discardPaddingNs = discardPaddingNs;
        p.data.assign(buf, buf + len);
        pending_.push_back(std::move(p));
        // Where this packet ENDS, not where it starts. libwebm derives the
        // segment Duration from the last block's timestamp, which is the start
        // of the final frame — so a clip came out one frame short and a looping
        // player dropped its last frame. Tracked here, for both tracks, so
        // finish() can write the real end of the stream.
        const uint64_t durNs = (trackId == audioTrackId_ && cfg_.audioSampleRate > 0)
            ? (static_cast<uint64_t>(audioFrameSize_) * 1'000'000'000ULL /
               static_cast<uint64_t>(cfg_.audioSampleRate))
            : (1'000'000'000ULL * static_cast<uint64_t>(cfg_.fpsDen) /
               static_cast<uint64_t>(cfg_.fpsNum));
        const uint64_t end = pts_ns + durNs;
        if (end > streamEndNs_) streamEndNs_ = end;
        if (trackId == videoTrackId_) {
            hasVideoWatermark_ = true;
            if (pts_ns > videoWatermarkNs_) videoWatermarkNs_ = pts_ns;
        } else if (trackId == audioTrackId_) {
            hasAudioWatermark_ = true;
            if (pts_ns > audioWatermarkNs_) audioWatermarkNs_ = pts_ns;
        }
        // Stream-mux packets below the safe monotonic watermark for non-AV1
        // recordings (AV1 must write its av1C CodecPrivate before the first
        // block) so long recordings stay bounded in RAM.
        if (!hwInited_ && writerOpen_ && pending_.size() >= 64) {
            const bool needBoth = hasVideo_ && (cfg_.audioSampleRate > 0);
            if (!needBoth || (hasVideoWatermark_ && hasAudioWatermark_)) {
                const uint64_t watermark =
                    needBoth ? std::min(videoWatermarkNs_, audioWatermarkNs_) : UINT64_MAX;
                std::stable_sort(pending_.begin(), pending_.end(),
                    [](const PendingPacket& a, const PendingPacket& b) { return a.pts_ns < b.pts_ns; });
                size_t cut = 0;
                while (cut < pending_.size() && pending_[cut].pts_ns <= watermark) ++cut;
                if (cut > 0) {
                    for (size_t i = 0; i < cut; ++i) {
                        const auto& pkt = pending_[i];
                        const bool wrote = pkt.discardPaddingNs > 0
                            ? segment_.AddFrameWithDiscardPadding(
                                  pkt.data.data(), pkt.data.size(), pkt.discardPaddingNs,
                                  pkt.trackId, pkt.pts_ns, pkt.isKey)
                            : segment_.AddFrame(pkt.data.data(), pkt.data.size(),
                                                pkt.trackId, pkt.pts_ns, pkt.isKey);
                        if (!wrote) {
                            setErr("Segment::AddFrame failed during streaming mux");
                            break;
                        }
                        if (pkt.trackId == videoTrackId_) ++framesWritten_;
                    }
                    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(cut));
                }
            }
        }
    }
    bool flushPending() {
        std::vector<PendingPacket> batch;
        {
            std::lock_guard<std::mutex> lock(packetMutex_);
            batch.swap(pending_);
        }
        std::stable_sort(batch.begin(), batch.end(),
            [](const PendingPacket& a, const PendingPacket& b) {
                return a.pts_ns < b.pts_ns;
            });
        for (auto& p : batch) {
            const bool wrote = p.discardPaddingNs > 0
                ? segment_.AddFrameWithDiscardPadding(
                      p.data.data(), p.data.size(), p.discardPaddingNs,
                      p.trackId, p.pts_ns, p.isKey)
                : segment_.AddFrame(p.data.data(), p.data.size(),
                                    p.trackId, p.pts_ns, p.isKey);
            if (!wrote) {
                setErr("Segment::AddFrame failed during flush");
                return false;
            }
            if (p.trackId == videoTrackId_) ++framesWritten_;
        }
        return true;
    }

    bool drainPackets() {
        bool gotAny = false;
        const void* iter = nullptr;
        const vpx_codec_cx_pkt_t* pkt = nullptr;
        while ((pkt = vpx_codec_get_cx_data(&codec_, &iter)) != nullptr) {
            if (pkt->kind != VPX_CODEC_CX_FRAME_PKT) continue;
            const bool isKey = (pkt->data.frame.flags & VPX_FRAME_IS_KEY) != 0;
            // Convert PTS in timebase units (1 unit = fpsDen/fpsNum sec) to ns.
            const uint64_t pts_ns =
                (static_cast<uint64_t>(pkt->data.frame.pts) *
                 static_cast<uint64_t>(cfg_.fpsDen) * 1'000'000'000ULL) /
                static_cast<uint64_t>(cfg_.fpsNum);
            enqueuePacket(pts_ns, videoTrackId_, isKey,
                          static_cast<const uint8_t*>(pkt->data.frame.buf),
                          pkt->data.frame.sz);
            gotAny = true;
        }
        return gotAny;
    }

    Config cfg_{};
    // End of the latest packet on any track, in ns — the file's true duration.
    uint64_t streamEndNs_ = 0;
    int deadline_ = VPX_DL_GOOD_QUALITY;
    vpx_codec_ctx_t codec_{};
    vpx_image_t image_{};
    bool codecInited_ = false;
    bool imgInited_ = false;

    // AV1: the hardware encoder, and the track's CodecPrivate from its first keyframe.
#if BRO_VIDEO_HAS_BROVIDEO
    std::unique_ptr<brovideo::Encoder> hw_;
#endif
    bool hwInited_ = false;
    std::vector<uint8_t> av1Private_;
    uint64_t framesQueuedHw_ = 0;
    std::string backend_;

    mkvmuxer::MkvWriter writer_;
    mkvmuxer::Segment segment_;
    bool writerOpen_ = false;
    uint64_t videoTrackId_ = 0;
    uint64_t audioTrackId_ = 0;

    OpusEncoder* opusEnc_ = nullptr;
    int audioPreSkip48k_ = 0;           // encoder lookahead, in 48 kHz samples
    int audioFrameSize_ = 0;            // samples per channel per Opus packet
    int64_t audioFramesEncoded_ = 0;    // running PTS in input samples
    std::vector<float> audioPcmBuf_;    // interleaved staging for partial fills
    std::vector<uint8_t> audioOutBuf_;

    std::vector<PendingPacket> pending_;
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

} // namespace

std::unique_ptr<WebmEncoder> WebmEncoder::create(const std::string& path,
                                                 const Config& cfg,
                                                 std::string* err) {
    auto enc = std::make_unique<WebmEncoderImpl>();
    if (!enc->open(path, cfg, err)) return nullptr;
    return enc;
}

} // namespace bro::video
