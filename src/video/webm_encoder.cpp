#include "video/webm_encoder_internal.h"

#include "video/mp4_writer.h"
#include "video/webm_writer.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace bro::video {

namespace detail {

namespace {

unsigned int autoBitrateKbps(int width, int height, int fpsNum, int fpsDen, bool h264) {
    // ~0.07 bits per pixel per frame is a reasonable VP9 visually-lossless
    // floor for synthetic / pixel-art content. We're encoding from RGBA in
    // a sprite/screen-recording context, not natural video, so we err on
    // the side of preserving sharp edges. Cap at 8 Mbit/s so an unconfigured
    // 4K capture doesn't produce a 50 MB/s file by accident.
    const double bps = double(width) * height *
                       (double(fpsNum) / std::max(1, fpsDen)) * (h264 ? 0.12 : 0.07);
    unsigned int kbps = static_cast<unsigned int>(bps / 1000.0);
    if (kbps < 200) kbps = 200;
    return std::min(kbps, h264 ? 24000u : 8000u);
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

bool namedMp4(const std::string& path) {
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos) return false;
    std::string end = path.substr(dot);
    for (char& c : end) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return end == ".mp4" || end == ".m4v" || end == ".m4a" || end == ".mov";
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
            autoBitrateKbps(cfg_.width, cfg_.height, cfg_.fpsNum, cfg_.fpsDen, cfg_.codec == Codec::H264));
    }
    deadline_ = qualityToDeadline(cfg_.quality);
    if (cfg_.hdr && (!hasVideo_ || cfg_.codec != Codec::AV1)) {
        setErr("HDR is encoded as AV1 (codec 'av1')");
        if (err) *err = lastErr_;
        return false;
    }

    if (!namedMp4(path) && ((hasVideo_ && cfg_.codec == Codec::H264) || (cfg_.audioSampleRate > 0 && cfg_.sound == Sound::AAC))) {
        setErr("H.264 and AAC go into an MP4 file: name it .mp4 (or .m4a, sound alone)");
        if (err) *err = lastErr_;
        return false;
    }

    if (hasVideo_ && !(cfg_.codec == Codec::VP9 ? initVideoCodec(err) : initHardwareCodec(err))) return false;

    auto abortOpen = [&] {
        if (imgInited_) {
            vpx_img_free(&image_);
            imgInited_ = false;
        }
        if (codecInited_) {
            vpx_codec_destroy(&codec_);
            codecInited_ = false;
        }
        hw_.reset();
        hwInited_ = false;
        if (opusEnc_) {
            opus_encoder_destroy(opusEnc_);
            opusEnc_ = nullptr;
        }
        finished_ = true;
        if (err) *err = lastErr_;
        return false;
    };

    if (hasVideo_) writerTracks_.push_back(videoTrack());
    if (cfg_.audioSampleRate > 0 && !initAudioTrack()) return abortOpen();
    if (namedMp4(path)) {
        const Mp4Layout layout = cfg_.fragmented ? Mp4Layout::Fragmented : cfg_.fastStart ? Mp4Layout::FastStart : Mp4Layout::Plain;
        writer_ = std::make_unique<Mp4Writer>(writerTracks_, layout);
    } else {
        writer_ = std::make_unique<WebmWriter>(writerTracks_);
    }
    if (!writer_->open(path)) {
        setErr("the file cannot be written: " + path);
        return abortOpen();
    }
    writerOpen_ = true;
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
        setErr("NV12 / P010 frames are the system encoder's (codec 'av1' or 'h264')");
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
    if (!hasSound()) return true;  // no audio track configured — silent no-op
    if (finished_) {
        setErr("addAudioFramesPCM after finish");
        return false;
    }
    if (!interleaved || frameCount <= 0) return true;

    if (aacEnc_) {
        std::vector<std::vector<uint8_t>> packets;
        aacEnc_->add(interleaved, static_cast<size_t>(frameCount), packets);
        enqueueAac(packets, 0);
        return true;
    }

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
    if (aacEnc_) {
        std::vector<std::vector<uint8_t>> packets;
        const int over = aacEnc_->finish(packets);
        enqueueAac(packets, over);
        aacEnc_.reset();
    }

    if (writerOpen_) {
        if (ok) {
            std::lock_guard<std::mutex> lock(packetMutex_);
            writePending(std::numeric_limits<int64_t>::max());
        }
        // To where the last packet ends, not where it starts: a looping
        // player would drop the last frame.
        if (!writer_->finish(static_cast<TimeNs>(streamEndNs_))) {
            setErr(writer_->lastError());
            ok = false;
        }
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
    hw_.reset();
    hwInited_ = false;
    return ok;
}

WriterTrack WebmEncoderImpl::videoTrack() const {
    WriterTrack t;
    t.info.id = videoTrackId_;
    t.info.codec = cfg_.codec == Codec::AV1 ? video::Codec::AV1 : cfg_.codec == Codec::H264 ? video::Codec::H264 : video::Codec::VP9;
    t.info.width = static_cast<uint32_t>(cfg_.width);
    t.info.height = static_cast<uint32_t>(cfg_.height);
    t.info.frameRate = double(cfg_.fpsNum) / double(cfg_.fpsDen);
    t.frameDuration = static_cast<TimeNs>(1.0e9 / t.info.frameRate);
    const int rot = ((cfg_.rotationDegrees % 360) + 360) % 360;
    if (rot == 90 || rot == 180 || rot == 270) t.info.rotationDegrees = rot;
    if (cfg_.hdr) {
        // HDR10: what a player needs to show the PQ signal as HDR (without
        // it, BT.709 is assumed and the picture plays washed out).
        t.info.colour = {9, 16, 9, false};   // BT.2020, SMPTE ST 2084 (PQ)
        t.bits = 10;
        HdrGrade& g = t.info.hdr;
        g.red[0] = 0.708f;     g.red[1] = 0.292f;
        g.green[0] = 0.170f;   g.green[1] = 0.797f;
        g.blue[0] = 0.131f;    g.blue[1] = 0.046f;
        g.white[0] = 0.3127f;  g.white[1] = 0.3290f;
        g.maxLuminance = 1000.0f;
        g.minLuminance = 0.0001f;
    } else {
        // BT.709 at every size: unsaid, a player takes a small picture for
        // BT.601 and its colours come out shifted.
        t.info.colour = {1, 1, 1, false};
    }
    return t;
}

void WebmEncoderImpl::enqueuePacket(uint64_t pts_ns, uint32_t trackId, bool isKey,
                                    const uint8_t* buf, size_t len,
                                    int64_t discardPaddingNs) {
    // (Video packets come from the encoder's thread, audio's from the
    // caller's.)
    std::lock_guard<std::mutex> lock(packetMutex_);
    // Where this packet ends, on either track: the file is that long.
    const uint64_t durNs = (trackId == audioTrackId_ && cfg_.audioSampleRate > 0)
        ? (static_cast<uint64_t>(audioFrameSize_) * 1'000'000'000ULL /
           static_cast<uint64_t>(cfg_.audioSampleRate))
        : (1'000'000'000ULL * static_cast<uint64_t>(cfg_.fpsDen) /
           static_cast<uint64_t>(cfg_.fpsNum));
    const uint64_t end = pts_ns + durNs;
    if (end > streamEndNs_) streamEndNs_ = end;
    MediaPacket p;
    p.trackId = trackId;
    p.kind = trackId == videoTrackId_ ? TrackKind::Video : TrackKind::Audio;
    p.keyframe = isKey;
    p.pts = p.dts = static_cast<TimeNs>(pts_ns);
    p.duration = static_cast<TimeNs>(durNs);
    p.discard = discardPaddingNs;
    p.data = std::make_shared<std::vector<uint8_t>>(buf, buf + len);
    pending_.push_back(std::move(p));
    if (trackId == videoTrackId_) {
        hasVideoWatermark_ = true;
        if (pts_ns > videoWatermarkNs_) videoWatermarkNs_ = pts_ns;
    } else if (trackId == audioTrackId_) {
        hasAudioWatermark_ = true;
        if (pts_ns > audioWatermarkNs_) audioWatermarkNs_ = pts_ns;
    }
    // Stream-mux packets below the safe monotonic watermark so long
    // recordings stay bounded in RAM. AV1 and H.264 wait for their first
    // keyframe, which says the track's CodecPrivate.
    if ((!hwInited_ || described_) && writerOpen_ && pending_.size() >= 64) {
        const bool needBoth = hasVideo_ && (cfg_.audioSampleRate > 0);
        if (!needBoth)
            writePending(std::numeric_limits<int64_t>::max());
        else if (hasVideoWatermark_ && hasAudioWatermark_)
            writePending(static_cast<int64_t>(std::min(videoWatermarkNs_, audioWatermarkNs_)));
    }
}

void WebmEncoderImpl::writePending(int64_t until) {
    std::stable_sort(pending_.begin(), pending_.end(),
        [](const MediaPacket& a, const MediaPacket& b) { return a.pts < b.pts; });
    size_t cut = 0;
    for (; cut < pending_.size() && pending_[cut].pts <= until; ++cut) {
        writer_->add(pending_[cut]);
        if (pending_[cut].trackId == videoTrackId_) ++framesWritten_;
    }
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(cut));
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
