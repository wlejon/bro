#include "video/webm_encoder_internal.h"

#include "video/av1_obu.h"
#include "video/avc_config.h"
#include "video/rgba_to_yuv.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace bro::video::detail {

namespace {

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

} // namespace

// The video half of open(), lifted out so a sound-only file simply does
// not run it. Everything below the muxer is shared.
bool WebmEncoderImpl::initVideoCodec(std::string* err) {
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
    // rgbaToI420's matrix and range, said in the stream itself.
    vpx_codec_control(&codec_, VP9E_SET_COLOR_SPACE, VPX_CS_BT_709);
    vpx_codec_control(&codec_, VP9E_SET_COLOR_RANGE, VPX_CR_STUDIO_RANGE);

    if (!vpx_img_alloc(&image_, VPX_IMG_FMT_I420, cfg_.width, cfg_.height, 1)) {
        setErr("vpx_img_alloc failed");
        if (err) *err = lastErr_;
        return false;
    }
    imgInited_ = true;
    return true;
}

// AV1 and H.264: brovideo's encoder for this machine, one packet a frame.
// AV1 has no software fallback (there is none here, and VP9 is the software
// path); its packets are temporal units of OBUs. H.264's are Annex B.
bool WebmEncoderImpl::initHardwareCodec(std::string* err) {
    brovideo::EncoderConfig ec;
    const bool h264 = cfg_.codec == Codec::H264;
    ec.codec = h264 ? brovideo::Codec::H264 : brovideo::Codec::AV1;
    ec.color = cfg_.hdr ? brovideo::ColorSpace::Bt2100Pq : brovideo::ColorSpace::Bt709;
    ec.width = static_cast<uint32_t>(cfg_.width);
    ec.height = static_cast<uint32_t>(cfg_.height);
    ec.fps = static_cast<uint32_t>(std::max(1, (cfg_.fpsNum + cfg_.fpsDen / 2) / cfg_.fpsDen));
    ec.bitrate_kbps = static_cast<uint32_t>(cfg_.targetBitrateKbps);
    ec.allow_software = h264;
    std::string e;
    hw_ = brovideo::create_encoder(ec, &e);
    if (!hw_) {
        setErr((h264 ? "no H.264 encoder: " : "no hardware AV1 encoder: ") + e);
        if (err) *err = lastErr_;
        return false;
    }
    backend_ = hw_->info().description;
    if (backend_.empty()) backend_ = h264 ? "h264" : "hardware av1";
    hwInited_ = true;
    return true;
}

bool WebmEncoderImpl::initAacTrack() {
    std::string why;
    aacEnc_ = broaudio::AacEncoder::create({cfg_.audioSampleRate, cfg_.audioChannels, cfg_.audioBitrateKbps * 1000}, &why);
    if (!aacEnc_) {
        setErr(why);
        return false;
    }
    WriterTrack t;
    t.info.id = audioTrackId_;
    t.info.kind = TrackKind::Audio;
    t.info.codec = video::Codec::AAC;
    t.info.sampleRate = static_cast<uint32_t>(cfg_.audioSampleRate);
    t.info.channels = static_cast<uint32_t>(cfg_.audioChannels);
    t.info.codecPrivate = aacEnc_->config();
    t.delay = static_cast<int64_t>(broaudio::AacEncoder::kDelay) * 1'000'000'000LL / cfg_.audioSampleRate;
    writerTracks_.push_back(std::move(t));
    audioFrameSize_ = broaudio::AacEncoder::kFrames;
    return true;
}

// Packets as they come, one after another; `over` frames at the end of the last are nothing.
void WebmEncoderImpl::enqueueAac(const std::vector<std::vector<uint8_t>>& packets, int over) {
    for (const std::vector<uint8_t>& p : packets) {
        const uint64_t pts = static_cast<uint64_t>(audioFramesEncoded_) * 1'000'000'000ULL / static_cast<uint64_t>(cfg_.audioSampleRate);
        const int64_t discard = &p == &packets.back() ? static_cast<int64_t>(over) * 1'000'000'000LL / cfg_.audioSampleRate : 0;
        enqueuePacket(pts, audioTrackId_, /*isKey=*/true, p.data(), p.size(), discard);
        audioFramesEncoded_ += audioFrameSize_;
    }
}

bool WebmEncoderImpl::initAudioTrack() {
    if (cfg_.sound == Sound::AAC) return initAacTrack();
    if (!isOpusSampleRate(cfg_.audioSampleRate)) {
        setErr("audioSampleRate must be 8000, 12000, 16000, 24000, or 48000");
        return false;
    }
    if (cfg_.audioChannels < 1 || cfg_.audioChannels > 2) {
        setErr("audioChannels must be 1 or 2");
        return false;
    }
    int oerr = 0;
    opusEnc_ = opus_encoder_create(cfg_.audioSampleRate,
                                   cfg_.audioChannels,
                                   OPUS_APPLICATION_AUDIO, &oerr);
    if (!opusEnc_ || oerr != OPUS_OK) {
        setErr(std::string("opus_encoder_create failed: ") +
               opus_strerror(oerr));
        return false;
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

    WriterTrack t;
    t.info.id = audioTrackId_;
    t.info.kind = TrackKind::Audio;
    t.info.codec = video::Codec::Opus;
    t.info.sampleRate = static_cast<uint32_t>(cfg_.audioSampleRate);
    t.info.channels = static_cast<uint32_t>(cfg_.audioChannels);
    t.info.codecPrivate = makeOpusHead(cfg_.audioChannels, cfg_.audioSampleRate, preSkip48k);
    t.delay = static_cast<int64_t>(preSkip48k) * 1'000'000'000LL / 48000;
    writerTracks_.push_back(std::move(t));

    // Frame size: 20 ms Opus packets — best size/latency tradeoff.
    audioFrameSize_ = cfg_.audioSampleRate / 50;
    audioPcmBuf_.reserve(static_cast<size_t>(audioFrameSize_) *
                         cfg_.audioChannels);
    audioOutBuf_.resize(4000);  // libopus max recommended packet size
    return true;
}

// The encoder's thread: each queued frame converted and encoded in turn,
// until finish() asks it to stop and the queue is empty.
void WebmEncoderImpl::encodeLoop() {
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

// One frame through the system's encoder into a packet as the file has it:
// AV1's temporal delimiter dropped, H.264's units with their lengths. The
// first keyframe says the track's CodecPrivate.
bool WebmEncoderImpl::encodeHardware(const std::vector<uint8_t>& rgba, std::string& e) {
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
        e = "the encoder failed: " + why;
        return false;
    }
    const bool h264 = cfg_.codec == Codec::H264;
    if (!described_) {
        std::vector<uint8_t> about = !pkt.keyframe ? std::vector<uint8_t>{} : h264 ? avcCodecPrivate(pkt.data) : av1CodecPrivate(pkt.data);
        if (about.empty()) {
            e = "the first picture does not say how it is coded";
            return false;
        }
        std::lock_guard<std::mutex> lock(packetMutex_);
        writer_->setCodecPrivate(videoTrackId_, std::move(about));
        described_ = true;
    }
    const std::vector<uint8_t> block = h264 ? avcSample(pkt.data) : av1BlockFromTemporalUnit(pkt.data);
    if (block.empty()) {
        e = "the encoder gave no picture";
        return false;
    }
    enqueuePacket(ptsNs, videoTrackId_, pkt.keyframe, block.data(), block.size());
    ++frameIndex_;
    return true;
}

// Pull all available packets from the encoder and mux them. Returns true
// if at least one packet was consumed (used by the flush loop to know
// whether to feed another null image).
bool WebmEncoderImpl::drainPackets() {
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

bool WebmEncoderImpl::encodeOpusFrame(const float* pcm, int frameSize, int64_t discardPaddingNs) {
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

bool WebmEncoderImpl::flushVideoCodec() {
    // Flush: feed null images until no more packets emerge.
    while (true) {
        if (vpx_codec_encode(&codec_, nullptr,
                             static_cast<vpx_codec_pts_t>(frameIndex_), 1,
                             0, deadline_) != VPX_CODEC_OK) {
            setErr("vpx_codec_encode flush failed");
            return false;
        }
        bool gotAny = drainPackets();
        if (!gotAny) break;
        ++frameIndex_;
    }
    return true;
}

// Drain any partial Opus frame, zero-padded up to a full packet. Tag
// the block with DiscardPadding so the decoder drops the trailing
// silence and the track ends at the intended sample count. The amount
// to discard is the zero fill MINUS the encoder pre-skip: the decoder
// only emits (fed - preSkip) samples, so the last preSkip samples of
// real audio are still in the pipeline and the tail is already that
// much shorter. Computed in the Opus 48 kHz output domain, clamped ≥ 0.
bool WebmEncoderImpl::flushAudioCodec() {
    const int ch = cfg_.audioChannels;
    const int validPerCh = static_cast<int>(audioPcmBuf_.size() / ch);
    const int padPerCh = audioFrameSize_ - validPerCh;   // zero-filled tail
    audioPcmBuf_.resize(static_cast<size_t>(audioFrameSize_) * ch, 0.0f);
    const int64_t padPer48k =
        static_cast<int64_t>(padPerCh) * 48000 / cfg_.audioSampleRate;
    int64_t discard48k = padPer48k - audioPreSkip48k_;
    if (discard48k < 0) discard48k = 0;
    const int64_t discardNs = discard48k * 1'000'000'000LL / 48000;
    const bool ok = encodeOpusFrame(audioPcmBuf_.data(), audioFrameSize_, discardNs);
    audioPcmBuf_.clear();
    return ok;
}

} // namespace bro::video::detail
