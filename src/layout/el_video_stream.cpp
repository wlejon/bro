// A media element whose source a page puts together itself (MediaSource):
// what it does while pieces are still to come. video/page_stream.h has them.

#include "layout/el_video.h"

#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "video/page_stream.h"
#include "video/video_pipeline.h"

#include <algorithm>
#include <cmath>

namespace bro::layout {

namespace {

constexpr bro::video::TimeNs kLow = 50'000'000;       // with no more than this left it waits
constexpr bro::video::TimeNs kEnough = 300'000'000;   // and goes on with this much

bro::video::TimeNs nsOf(double seconds) { return static_cast<bro::video::TimeNs>(std::min(seconds, 9e9) * 1e9); }

} // namespace

bool ElVideo::beginStream(const std::string& url) {
    stream_ = bro::video::PageStream::find(url);
    if (!stream_) return false;
    streamReopened_ = stream_->reopened();
    stream_->attach(true);
    return true;
}

void ElVideo::endStream() {
    if (stream_) stream_->attach(false);
    stream_.reset();
    streamTold_ = held_ = false;
    startAt_ = 0.0;
}

double ElVideo::streamDuration() const { return stream_->duration(); }

/// Before there is anything to play, a seek is where it will start; one to
/// what is not there yet is posted, and nobody waits. True when it can be made now.
bool ElVideo::seekStream(double seconds) {
    if (!std::isfinite(seconds)) return false;
    seconds = std::max(0.0, seconds);
    if (!pipeline_) {
        startAt_ = seconds;
        return false;
    }
    if (stream_->holds(nsOf(seconds), kEnough)) return true;
    const bool deferAudio = !pipeline_->isPlaying();
    pipeline_->seekTo(nsOf(seconds));
    reanchorAudio(seconds, deferAudio);
    return false;
}

std::vector<std::pair<double, double>> ElVideo::bufferedRanges() const {
    if (!stream_) {
        if (!hasPipeline()) return {};
        return {{0.0, duration()}};
    }
    std::vector<std::pair<double, double>> out;
    for (const bro::video::StreamRange& r : stream_->buffered()) out.emplace_back(r.start / 1e9, r.end / 1e9);
    return out;
}

std::vector<std::pair<double, double>> ElVideo::seekableRanges() const {
    if (!hasPipeline()) return {};
    const double length = duration();
    if (!stream_ || std::isfinite(length)) return {{0.0, length}};
    const auto there = bufferedRanges();
    if (there.empty()) return {};
    return {{0.0, there.back().second}};
}

/// Once a frame. False when a listener has taken the element, or its stream, away.
bool ElVideo::pumpStream() {
    const std::shared_ptr<bool> alive = alive_;
    const auto stream = stream_;
    const auto fire = [&](const char* type) {
        if (!elem_) return true;
        dom::Event evt(type, false, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(elem_, evt);
        return *alive && stream_ == stream;
    };

    if (errorCode_) return true;
    if (const int code = stream->failure()) {
        pause();
        errorCode_ = streamTold_ ? code : 4;
        errorMessage_ = code == 2 ? "MEDIA_ELEMENT_ERROR: the page could not get the stream" : "MEDIA_ELEMENT_ERROR: the stream cannot be decoded";
        pendingError_ = true;
        return true;
    }

    if (!streamTold_) {
        if (!stream->described()) return true;
        hasPicture_ = false;
        for (const bro::video::TrackInfo& t : stream->tracks()) {
            if (t.kind != bro::video::TrackKind::Video || hasPicture_) continue;
            hasPicture_ = true;
            rotation_ = t.rotationDegrees;
            const bool turned = rotation_ == 90 || rotation_ == 270;
            intrinsicWidth_ = static_cast<int>(turned ? t.height : t.width);
            intrinsicHeight_ = static_cast<int>(turned ? t.width : t.height);
        }
        streamTold_ = true;
        lastDurationSec_ = duration();
        if (!fire("loadedmetadata") || !fire("durationchange")) return false;
    }

    if (!pipeline_) {
        if (stream->buffered().empty() || !stream->holds(nsOf(startAt_), 0)) return true;
        const bool play = playWhenHere_;
        if (!openFile(stream->key())) return true;
        pendingLoadedMetadata_ = false;   // it was told
        streamReopened_ = stream->reopened();
        const double length = duration();
        pipeline_->setDurationNs(std::isfinite(length) ? nsOf(length) : 0);
        if (startAt_ > 0.0) seekTo(startAt_);
        if (play) this->play();
        playWhenHere_ = false;
        return true;
    }

    const double length = duration();
    pipeline_->setDurationNs(std::isfinite(length) ? nsOf(length) : 0);
    if (length != lastDurationSec_) {
        lastDurationSec_ = length;
        if (!fire("durationchange")) return false;
        if (!pipeline_) return true;
    }
    // What had read it to its end begins again from here.
    if (const int times = stream->reopened(); times != streamReopened_) {
        streamReopened_ = times;
        const double at = currentTime();
        pipeline_->seekTo(nsOf(at));
        reanchorAudio(at, !pipeline_->isPlaying());
    }

    const bro::video::TimeNs now = pipeline_->clockNs();
    stream->playedTo(now);
    if (!held_ && pipeline_->isPlaying() && !stream->holds(now, kLow)) {
        pipeline_->pause();
        dropAudioGate();
        stopAudioPlayback();
        held_ = true;
        return fire("waiting");
    }
    if (held_ && stream->holds(now, kEnough)) {
        held_ = false;
        if (isEnded()) pipeline_->play();   // for the end to be told
        else play();
    }
    return true;
}

} // namespace bro::layout
