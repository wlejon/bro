// Which of a resource's tracks a media element plays (audioTracks and
// videoTracks; js/media_tracks.js): any of sound, heard together, and one of
// pictures. Tracks chosen while it plays are opened on a thread, and taken by
// the pumpEvents that finds them there; what played goes on until then.

#include "layout/el_video.h"

#include "broaudio/engine.h"
#include "dom/element.h"
#include "video/audio_reader.h"
#include "video/media_backend.h"
#include "video/page_stream.h"
#include "video/video_pipeline.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace bro::layout {

/// What is being opened, for which tracks. Null where that failed.
struct ElVideo::Opening {
    std::vector<uint32_t> soundIds;   // empty: the sound stays as it is
    uint32_t pictureId = 0;           // 0: the picture does
    std::unique_ptr<bro::video::AudioReader> sound;
    std::unique_ptr<bro::video::VideoPipeline> picture;
};

std::vector<ElVideo::Track> ElVideo::tracks() const {
    std::vector<Track> out;
    if (stream_) {
        bool had[2] = {false, false};
        for (const bro::video::TrackInfo& t : stream_->tracks()) {
            const bool picture = t.kind == bro::video::TrackKind::Video;
            if (!picture && t.kind != bro::video::TrackKind::Audio) continue;
            out.push_back({t.id, picture, !had[picture], t.language});
            had[picture] = true;
        }
        return out;
    }
    if (!pipeline_) return out;
    for (const bro::video::TrackInfo& t : pipeline_->tracks()) {
        const bool picture = t.kind == bro::video::TrackKind::Video;
        if (!picture && t.kind != bro::video::TrackKind::Audio) continue;
        out.push_back({t.id, picture, t.id == (picture ? pipeline_->videoTrack() : pipeline_->audioTrack()), t.language});
    }
    return out;
}

void ElVideo::chooseTracks(std::vector<uint32_t> sounds, uint32_t picture) {
    if (live_ || (wantSounds_ == sounds && wantPicture_ == picture)) return;
    const bool newPicture = wantPicture_ != picture;
    wantSounds_ = std::move(sounds);
    wantPicture_ = picture;
    if (!pipeline_) return;   // openFile() opens those
    if (newPicture) showPicture();
    if (wantSounds_->empty()) closeStreamingAudio();
    openWanted();
}

/// The element is the size of the picture there is now, or shows none.
void ElVideo::showPicture() {
    invalidateCachedFrame();
    hasPicture_ = pipeline_->hasVideo() && !pictureOff();
    rotation_ = pipeline_->rotationDegrees();
    if (hasPicture_ && pipeline_->displayWidth() > 0 && pipeline_->displayHeight() > 0) {
        intrinsicWidth_ = pipeline_->displayWidth();
        intrinsicHeight_ = pipeline_->displayHeight();
    }
    if (elem_) elem_->markLayoutDirty();
}

/// Opens what is wanted and not there. One at a time: what was chosen
/// meanwhile is looked at when that has landed.
void ElVideo::openWanted() {
    if (opening_.valid() || !pipeline_) return;
    auto job = std::make_shared<Opening>();
    if (audioEngine_ && wantSounds_ && *wantSounds_ != soundTracks_) job->soundIds = *wantSounds_;
    if (wantPicture_ && *wantPicture_ != pictureTrack_) job->pictureId = *wantPicture_;
    if (job->soundIds.empty() && !job->pictureId) return;
    opened_ = job;
    const uint32_t rate = audioEngine_ ? static_cast<uint32_t>(audioEngine_->sampleRate()) : 0;
    // (The file and the stream are kept for as long as they are being opened.)
    opening_ = std::async(std::launch::async, [job, rate, path = openPath_, file = file_, stream = stream_] {
        if (!job->soundIds.empty()) {
            std::vector<uint32_t> ids = job->soundIds;
            job->sound = openSounds(path, ids, {}, rate);
        }
        if (!job->pictureId) return;
        auto p = std::make_unique<bro::video::VideoPipeline>();
        p->preferVideo(job->pictureId);
        if (p->open(path) && p->videoTrack() == job->pictureId) job->picture = std::move(p);
    });
}

void ElVideo::landTracks() {
    if (!opening_.valid() || !pipeline_ || opening_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    opening_.get();
    const std::shared_ptr<Opening> got = std::exchange(opened_, nullptr);
    const double at = currentTime();

    if (got->pictureId && wantPicture_ == got->pictureId) {
        pictureTrack_ = got->pictureId;   // also when it cannot be decoded: it is not tried again
        if (got->picture) {
            const bool playing = pipeline_->isPlaying();
            got->picture->setDurationNs(pipeline_->durationNs());
            got->picture->addCounts(pipeline_->counts());
            pipeline_ = std::move(got->picture);
            pipeline_->setRate(playbackRate_);
            updateClockSelection();
            if (playing) pipeline_->play();
            showPicture();
            // From where it is, or was being sent. The sound waits for it.
            seekAt_ = next_ = {};
            seekTo(at);
        }
    }
    if (!got->soundIds.empty() && wantSounds_ == got->soundIds) {
        if (got->sound) {
            closeStreamingAudio();
            audioReader_ = std::move(got->sound);
            if (createAudioRing()) {
                updateClockSelection();
                // While a seek is under way its own end starts the sound.
                if (seekAt_.at < 0.0) reanchorAudio(at, !pipeline_->isPlaying());
            } else {
                audioReader_.reset();
            }
        }
        soundTracks_ = got->soundIds;
    }
    openWanted();
}

std::pair<uint64_t, uint64_t> ElVideo::pictureCounts() const {
    if (live_) return {live_->shown, 0};
    if (!pipeline_) return {0, 0};
    const auto counts = pipeline_->counts();
    return {counts.shown, counts.dropped};
}

double ElVideo::pictureTook() const {
    return live_ || !pipeline_ || pipeline_->shownTook() < 0 ? -1.0 : pipeline_->shownTook() / 1e9;
}

void ElVideo::abandonOpening() {
    opened_.reset();
    // It ends on its own thread: waiting for the file here would stop the page.
    if (opening_.valid()) std::thread([f = std::move(opening_)]() mutable { f.wait(); }).detach();
}

} // namespace bro::layout
