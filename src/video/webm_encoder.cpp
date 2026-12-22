#include "video/webm_encoder_internal.h"

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstring>

#if defined(_WIN32)
// The Colour and MasteringMetadata constructors (inline) read these, and
// vcpkg's webm.dll exports no data; defined here with libwebm's own values
// (mkvmuxer.cc). Elsewhere libwebm is static and defines them.
const float mkvmuxer::MasteringMetadata::kValueNotPresent = FLT_MAX;
const uint64_t mkvmuxer::Colour::kValueNotPresent = UINT64_MAX;
#endif

namespace bro::video {

namespace detail {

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

// Frames copied and waiting for the encoding thread. A caller that runs
// ahead of the encoder waits on the oldest; at 1080p this is about 33 MB.
constexpr size_t kQueuedFrames = 4;

int qualityToDeadline(WebmEncoder::Quality q) {
    switch (q) {
        case WebmEncoder::Quality::Realtime: return VPX_DL_REALTIME;
        case WebmEncoder::Quality::Best:     return VPX_DL_BEST_QUALITY;
        case WebmEncoder::Quality::Good:
        default:                             return VPX_DL_GOOD_QUALITY;
    }
}

} // namespace

bool WebmEncoderImpl::open(const std::string& path, const Config& cfg, std::string* err) {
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
    if (cfg_.audioSampleRate > 0 && !initAudioTrack()) return abortOpen();

    return true;
}

bool WebmEncoderImpl::addFrameRGBA(const uint8_t* rgba, int srcStride) {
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

bool WebmEncoderImpl::addFrameYuv(const uint8_t* yuv) {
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

// The frame is copied and encoded on the encoder's thread, so the caller
// goes on to its next frame (a renderer keeps its GPU busy rather than
// idling through the encode). An encode that failed says so at the next
// frame or at finish(). Its size says its format: width x height x 4 is
// RGBA, x 1.5 NV12, x 3 P010.
bool WebmEncoderImpl::queueFrame(const uint8_t* src, int srcStride, size_t row, int rows) {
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

bool WebmEncoderImpl::addAudioFramesPCM(const float* interleaved, int frameCount) {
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

bool WebmEncoderImpl::finish() {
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
    if (codecInited_ && ok && !flushVideoCodec()) ok = false;
    if (opusEnc_ && !audioPcmBuf_.empty() && !flushAudioCodec()) ok = false;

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

bool WebmEncoderImpl::addVideoTrack(std::string* err) {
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
    } else {
        // BT.709 at every size: unsaid, a player takes a small picture for
        // BT.601 and its colours come out shifted.
        mkvmuxer::Colour colour;
        colour.set_matrix_coefficients(1);
        colour.set_range(mkvmuxer::Colour::kBroadcastRange);
        colour.set_transfer_characteristics(1);
        colour.set_primaries(1);
        if (!track->SetColour(colour)) {
            setErr("SetColour failed");
            if (err) *err = lastErr_;
            return false;
        }
    }
    // default_duration is in nanoseconds.
    track->set_default_duration(static_cast<uint64_t>(1.0e9 / frameRate));
    return true;
}

void WebmEncoderImpl::enqueuePacket(uint64_t pts_ns, uint64_t trackId, bool isKey,
                                    const uint8_t* buf, size_t len,
                                    int64_t discardPaddingNs) {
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

bool WebmEncoderImpl::flushPending() {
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

} // namespace detail

std::unique_ptr<WebmEncoder> WebmEncoder::create(const std::string& path,
                                                 const Config& cfg,
                                                 std::string* err) {
    auto enc = std::make_unique<detail::WebmEncoderImpl>();
    if (!enc->open(path, cfg, err)) return nullptr;
    return enc;
}

} // namespace bro::video
