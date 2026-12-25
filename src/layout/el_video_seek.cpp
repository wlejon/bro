// Moving a media element to another moment. A seek is posted and nobody waits
// for it: the picture shown stays until the one asked for is there, and the
// sound starts again with it. What a page is told of it is in pumpEvents.

#include "layout/el_video.h"

#include "dom/document.h"
#include "dom/element.h"
#include "video/page_stream.h"
#include "video/video_pipeline.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::layout {

double ElVideo::currentTime() const {
    if (live_) return live_->time;
    if (next_.at >= 0.0) return next_.at;
    return pipeline_ ? std::max(rest_, pipeline_->currentPts() / 1e9) : startAt_;
}

double ElVideo::pictureTime() const {
    if (live_) return live_->time;
    return pipeline_ ? pipeline_->shownPts() / 1e9 : 0.0;
}

void ElVideo::seek(double seconds, bool near) {
    if (live_ || !std::isfinite(seconds)) return;
    seconds = std::max(0.0, seconds);
    if (!pipeline_) {
        startAt_ = seconds;   // where it begins, once there is something
        return;
    }
    seeking_ = seekUntold_ = true;
    seekTo(seconds, near);
}

void ElVideo::seekTo(double seconds, bool near) {
    if (!pipeline_) return;
    if (const double length = duration(); length > 0.0) seconds = std::min(seconds, length);
    endedFired_ = false;
    // One is under way: it is let land first, and only the last of those asked
    // for meanwhile follows. A playhead dragged along shows pictures so, where
    // each seek ending the one before it would show none until it is let go.
    if (seekAt_.at >= 0.0) {
        next_ = {seconds, near};
        return;
    }
    postSeek({seconds, near});
}

void ElVideo::postSeek(Seek to) {
    seekAt_ = to;
    next_ = {};
    rest_ = to.near ? -1.0 : to.at;
    const auto ns = static_cast<bro::video::TimeNs>(to.at * 1e9);
    dropAudioGate();
    stopAudioPlayback();
    if (to.near) pipeline_->seekNear(ns);
    else pipeline_->seekTo(ns);
    // Drawn again until it is there, as a playing one is (Engine::pumpVideoEvents).
    if (elem_ && elem_->document()) elem_->document()->markPaintDirty();
    land();
}

bool ElVideo::land() {
    if (seekAt_.at < 0.0 || pipeline_->isLanding()) return false;
    // To a part of a page's stream that is still to come.
    if (stream_ && !stream_->holds(std::llround(seekAt_.at * 1e9), 0)) return false;
    const Seek was = std::exchange(seekAt_, {});
    if (next_.at >= 0.0) {
        postSeek(next_);
        return true;
    }
    reanchorAudio(was.near ? currentTime() : was.at, !pipeline_->isPlaying());
    return false;
}

void ElVideo::advancePipeline() {
    if (!pipeline_) return;
    do {
        // Nor for a picture the page has not appended yet.
        const bool toCome = stream_ && seekAt_.at >= 0.0 && !stream_->holds(std::llround(seekAt_.at * 1e9), 0);
        if (!held_ && !toCome) pipeline_->flush();
        pipeline_->advance();
    } while (land());
}

int ElVideo::stepFrame(int frames) {
    if (!pipeline_ || frames == 0) return 0;
    if (seekAt_.at >= 0.0) advancePipeline();   // from where it lands
    const bool deferAudio = !pipeline_->isPlaying();
    const int dir = frames > 0 ? 1 : -1;
    const int64_t want = frames > 0 ? frames : -static_cast<int64_t>(frames);
    int64_t done = 0;
    while (done < want && pipeline_->stepFrame(dir)) ++done;
    if (done > 0) {
        rest_ = -1.0;
        reanchorAudio(currentTime(), deferAudio);
    }
    return static_cast<int>(done);
}

// Shared tail of every deliberate jump in the timeline.
void ElVideo::reanchorAudio(double seconds, bool deferAudio) {
    // Seek can move playback away from the end; let ended fire again if the
    // stream is re-played past its tail, and force the next timeupdate.
    endedFired_ = false;
    lastTimeUpdateSec_ = -1.0;
    // Tearing down and refilling the audio ring costs more than a short step
    // is worth. While paused nothing is being heard, so the ring does not have
    // to be rebuilt at all: remember where it owes us and re-anchor on the
    // next play().
    // Whichever route, a jump is a jump: nothing that was waiting for the
    // picture at the position being left may open on this one.
    dropAudioGate();
    if (audioStreamId_ >= 0) {
        if (deferAudio) audioSeekPending_ = seconds;
        else restartStreamingAudio(seconds);
    }
}

} // namespace bro::layout
