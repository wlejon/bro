#include "video/frame_reader.h"

#include "video/media_backend.h"
#include "video/media_source.h"
#include "video/video_decoder.h"
#include "util/yuv_to_rgb.h"

#include <algorithm>
#include <cstring>

namespace bro::video {

namespace {

// A decoded picture with planes of its own: the decoder reuses its buffer on
// the next decode, and the reader holds a picture across calls.
struct HeldFrame {
    bool valid = false, bt709 = false;
    TimeNs pts = 0;
    int w = 0, h = 0, sy = 0, su = 0, sv = 0;
    std::vector<uint8_t> y, u, v;

    void copyFrom(const VideoFrame& f) {
        valid = true;
        bt709 = f.bt709;
        pts = f.pts;
        w = static_cast<int>(f.width);
        h = static_cast<int>(f.height);
        const int ch = (h + 1) / 2;
        sy = f.strideY;
        su = f.strideU;
        sv = f.strideV;
        y.assign(f.y, f.y + static_cast<size_t>(sy) * h);
        u.assign(f.u, f.u + static_cast<size_t>(su) * ch);
        v.assign(f.v, f.v + static_cast<size_t>(sv) * ch);
    }
};

// A jump ahead longer than this seeks rather than decoding through.
constexpr TimeNs kResumeGapNs = 2000000000LL;

}  // namespace

struct VideoFrameReader::State {
    MediaBackend backend;
    std::unique_ptr<MediaSource> source;
    std::unique_ptr<VideoDecoder> dec;
    TrackInfo track;
    TimeNs duration = 0;
    HeldFrame held;     // the picture last shown
    HeldFrame ahead;    // the next one, decoded already
    bool eof = false;   // the decoder has given its last picture

    // The next decoded picture into `ahead`; false at the end.
    bool pull() {
        VideoFrame f;
        if (dec->nextFrame(f)) {
            ahead.copyFrom(f);
            return true;
        }
        if (eof) return false;
        MediaPacket pkt;
        for (int guard = 0; guard < 100000; ++guard) {
            if (!source->readPacket(pkt)) {
                // Out of packets is not out of pictures: a reordering codec
                // still holds the tail of the file.
                dec->drain();
                eof = true;
                if (dec->nextFrame(f)) {
                    ahead.copyFrom(f);
                    return true;
                }
                return false;
            }
            if (pkt.trackId != track.id) continue;
            if (!dec->decode(pkt)) continue;
            if (dec->nextFrame(f)) {
                ahead.copyFrom(f);
                return true;
            }
        }
        return false;
    }

    void seek(TimeNs t) {
        source->seekTo(t);
        dec->flush();
        held.valid = false;
        ahead.valid = false;
        eof = false;
    }
};

VideoFrameReader::VideoFrameReader() : s_(std::make_unique<State>()) {}
VideoFrameReader::~VideoFrameReader() = default;

bool VideoFrameReader::open(const std::string& path, std::string& why) {
    for (const auto& backend : mediaBackends()) {
        if (!backend.open) continue;
        auto source = backend.open(path);
        if (!source) continue;
        const TrackInfo* video = nullptr;
        for (const auto& t : source->tracks())
            if (t.kind == TrackKind::Video) { video = &t; break; }
        if (!video || !video->width || !video->height) {
            why = "the file has no video track";
            return false;
        }
        auto dec = backend.makeVideoDecoder ? backend.makeVideoDecoder(*video) : nullptr;
        if (!dec) {
            why = "no decoder for the file's video codec";
            return false;
        }
        s_->track = *video;
        s_->duration = video->durationNs;
        if (s_->duration <= 0)
            for (const auto& t : source->tracks()) s_->duration = std::max(s_->duration, t.durationNs);
        source->setActiveTracks({video->id});
        s_->backend = backend;
        s_->source = std::move(source);
        s_->dec = std::move(dec);
        return true;
    }
    why = "no media backend opens the file (bro reads WebM: VP8/VP9 video)";
    return false;
}

int VideoFrameReader::rotation() const { return ((s_->track.rotationDegrees % 360) + 360) % 360; }
int VideoFrameReader::width() const {
    const int r = rotation();
    return static_cast<int>((r == 90 || r == 270) ? s_->track.height : s_->track.width);
}
int VideoFrameReader::height() const {
    const int r = rotation();
    return static_cast<int>((r == 90 || r == 270) ? s_->track.width : s_->track.height);
}
double VideoFrameReader::frameRate() const { return s_->track.frameRate; }
TimeNs VideoFrameReader::duration() const { return s_->duration; }

bool VideoFrameReader::frameAt(TimeNs t, int outW, int outH, std::vector<uint8_t>& rgba, TimeNs& pts) {
    State& s = *s_;
    if (!s.dec) return false;
    // Back before the picture held, or far ahead of it: seek.
    if (s.held.valid && (t < s.held.pts || t - s.held.pts > kResumeGapNs)) s.seek(t);
    if (!s.held.valid && !s.ahead.valid) {
        if (!s.pull()) {
            // Nothing after a seek (to the very end): start over from the top.
            s.seek(0);
            if (!s.pull()) return false;
        }
    }
    // Walk forward: a picture whose time has come becomes the one shown.
    for (;;) {
        if (!s.ahead.valid && !s.pull()) break;
        if (s.ahead.pts > t && s.held.valid) break;
        std::swap(s.held, s.ahead);
        s.ahead.valid = false;
        if (s.held.pts > t) break;  // t is before the first picture
    }
    const HeldFrame& f = s.held;
    if (!f.valid) return false;
    const int dw = outW > 0 ? outW : width();
    const int dh = outH > 0 ? outH : height();
    rgba.assign(static_cast<size_t>(dw) * dh * 4, 0);
    util::i420ToRgbaScaled(f.y.data(), f.u.data(), f.v.data(), f.sy, f.su, f.sv, f.w, f.h,
                     rgba.data(), dw * 4, dw, dh, rotation(), f.bt709);
    pts = f.pts;
    return true;
}

}  // namespace bro::video
