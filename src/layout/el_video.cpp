#include "layout/el_video.h"

#include "render/image_store.h"
#include "render/renderer.h"

#include <cmath>
#include <future>
#include <limits>
#include <thread>

#include "broaudio/engine.h"
#include "broaudio/media_element_output.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/live_sound.h"
#include "util/asset_path.h"
#include "util/log.h"
#include "util/media_file.h"
#include "util/remote_asset.h"
#include "util/resource_interceptor.h"
#include "util/subresource_access.h"
#include "video/audio_reader.h"
#include "video/media_backend.h"
#include "video/media_support.h"
#include "video/picture.h"
#include "video/video_pipeline.h"

namespace bro::layout {

using bromath::cfromColor8;

// HTMLMediaElement spec allows 4–66 Hz. 250 ms of media time is well within
// that range and matches Chromium's low-rate path.
static constexpr double kTimeUpdateIntervalSec = 0.25;


// How much decoded audio to keep queued ahead of the mixer. Half a second
// absorbs a slow frame or a GC pause without the ring running dry, and is
// small enough that a seek doesn't have to throw much away.
static constexpr double kAudioBufferSeconds = 0.5;

// broaudio's live PCM streams are mono or stereo: AudioReader mixes a 5.1 track
// down to that.
static constexpr uint32_t kMaxStreamChannels = 2;

ElVideo::ElVideo(render::Renderer* renderer) : renderer_(renderer) {}
ElVideo::~ElVideo() {
    *alive_ = false;
    if (live_)
        for (const auto& sound : live_->sounds) sound->close();
    abandonFetch();
    closeStreamingAudio();
    endStream();
    pipeline_.reset();
}

void ElVideo::invalidateCachedFrame() {
    drawnFrame_.reset();
    drawnPicture_.reset();
}

void ElVideo::abandonFetch() {
    if (fetch_.valid()) std::thread([f = std::move(fetch_)]() mutable { f.wait(); }).detach();
}

void ElVideo::unload() {
    // networkState was not NETWORK_EMPTY: there is something to empty.
    const bool hadResource = hasPipeline() || errorCode_ != 0 || !currentSrc_.empty();
    if (live_)
        for (const auto& sound : live_->sounds) sound->close();
    live_.reset();
    // One still being fetched ends on its own thread: waiting for the network here would stop the page.
    abandonFetch();
    playWhenHere_ = false;
    // Setting .src twice used to leak the previous pipeline and leave the old
    // audio playing under the new video.
    closeStreamingAudio();
    stopAudioPlayback();
    endStream();
    pipeline_.reset();
    file_.reset();
    invalidateCachedFrame();
    currentSrc_.clear();
    hasPicture_ = true;
    intrinsicWidth_ = 300;
    intrinsicHeight_ = 150;
    rotation_ = 0;
    pendingLoadStart_ = false;
    pendingPlaying_ = false;
    pendingLoadedMetadata_ = false;
    pendingCanPlayThrough_ = false;
    pendingError_ = false;
    errorCode_ = 0;
    errorMessage_.clear();
    endedFired_ = false;
    waiting_ = false;
    lastTimeUpdateSec_ = -1.0;
    lastDurationSec_ = -1.0;
    if (hadResource) pendingEmptied_ = true;
}

std::string ElVideo::sourceOf(const dom::Element* el) {
    if (!el) return "";
    if (el->hasAttribute("src")) return el->getAttribute("src");
    for (const dom::Node* kid : el->childNodes()) {
        const auto* source = kid->nodeType() == dom::NodeType::Element ? static_cast<const dom::Element*>(kid) : nullptr;
        if (!source || (source->tagName() != "SOURCE" && source->tagName() != "source")) continue;
        const std::string src = source->getAttribute("src"), type = source->getAttribute("type");
        if (!src.empty() && (type.empty() || !bro::video::canPlayType(type).empty())) return src;
    }
    return "";
}

bool ElVideo::failLoad(const std::string& why) {
    errorCode_ = 4;  // MEDIA_ERR_SRC_NOT_SUPPORTED
    errorMessage_ = "MEDIA_ELEMENT_ERROR: " + why;
    pendingError_ = true;
    playWhenHere_ = false;
    return false;
}

bool ElVideo::load(const std::string& path) {
    if (live_) return true;  // srcObject wins over src
    // The load algorithm starts over from HAVE_NOTHING: a source that fails
    // to open must not leave the previous file's readyState, duration and
    // size describing the element.
    unload();
    // The bytes of a blob: or data: URL are the page's own.
    const bool own = path.rfind("blob:", 0) == 0 || path.rfind("data:", 0) == 0;
    std::string resolved = util::pathForAppUrl(path);
    if (resolved.empty()) resolved = elem_ && !own && !util::isHttpUrl(path) ? elem_->resolveUrl(path) : path;
    currentSrc_ = resolved;
    pendingLoadStart_ = true;
    if (own && beginStream(path)) return true;
    // The page named the file or URL: the host's access gate decides whether
    // it may be read or fetched (util/subresource_access.h). A refusal is a
    // load that failed.
    if (const std::string refused = own ? "" : util::subresourceRefusal(resolved); !refused.empty()) return failLoad(refused);
    // (A service worker may answer for a file as for a URL, in its own time.)
    if (util::isHttpUrl(resolved) || (!own && util::resourceInterceptorInstalled())) {
        fetch_ = std::async(std::launch::async, [resolved] { return util::mediaFileOf(resolved); });
        return true;
    }
    file_ = util::mediaFileOf(resolved);
    return openFile(file_->path);
}

bool ElVideo::openFile(const std::string& resolved) {
    if (resolved.empty()) return failLoad("cannot read '" + currentSrc_ + "'");
    // The sound's own source opens on a thread while the pipeline opens the
    // picture's: each reads the container's index, which for a long .mov is
    // 30-40 ms, and the two need nothing from each other. Taken below if the
    // file has sound to stream, dropped (on this thread, after the join) if not.
    std::future<OpenedSource> audioOpen;
    if (audioEngine_) audioOpen = std::async(std::launch::async, [resolved] { return openSource(resolved); });
    auto p = std::make_unique<bro::video::VideoPipeline>();
    if (!p->open(resolved)) {
        if (audioOpen.valid()) audioOpen.get();
        return failLoad("cannot open '" + currentSrc_ + "' (missing, or unsupported media container/codec)");
    }
    pipeline_ = std::move(p);
    // displayWidth/Height rather than frameWidth/Height: a clip recorded
    // sideways is 1920x1080 in the file and 1080x1920 on the page, and the
    // intrinsic size is what the page lays out against.
    //
    // A sound-only file keeps the 300x150 replaced-element fallback for
    // layout — a box of zero would collapse the element out of the page —
    // while videoWidth/videoHeight report 0, which is what "there is no
    // picture" means to a script.
    hasPicture_ = pipeline_->hasVideo();
    rotation_ = pipeline_->rotationDegrees();
    if (hasPicture_) {
        intrinsicWidth_ = pipeline_->displayWidth() > 0 ? pipeline_->displayWidth() : intrinsicWidth_;
        intrinsicHeight_ = pipeline_->displayHeight() > 0 ? pipeline_->displayHeight() : intrinsicHeight_;
    }
    // Apply IDL state that was set before/after the element had a pipeline:
    // rate goes to the freshly-created clock, and the "muted" content
    // attribute (reflected by defaultMuted) initializes the live muted state.
    pipeline_->setRate(playbackRate_);
    if (elem_ && elem_->hasAttribute("muted")) muted_ = true;
    // Prime the first frame so layout has something to show before play().
    pipeline_->advanceTo(0);
    pendingLoadedMetadata_ = true;
    pendingCanPlayThrough_ = true;
    endedFired_ = false;
    waiting_ = false;
    lastTimeUpdateSec_ = -1.0;

    // Audio runs on its own demuxer: VideoPipeline's source pumps video only
    // and drops audio packets, so the file is opened a second time.
    OpenedSource opened = audioOpen.valid() ? audioOpen.get() : OpenedSource{};
    if (audioEngine_ && pipeline_->audioDecoder()) openStreamingAudio(resolved, std::move(opened));
    return true;
}

ElVideo::OpenedSource ElVideo::openSource(const std::string& resolvedPath) {
    OpenedSource out;
    for (const auto& be : bro::video::mediaBackends()) {
        if (!be.open) continue;
        out.source = be.open(resolvedPath);
        if (out.source) {
            out.backend = std::make_shared<bro::video::MediaBackend>(be);
            break;
        }
    }
    return out;
}

// ── Streaming audio ────────────────────────────────────────────────────────

void ElVideo::openStreamingAudio(const std::string& resolvedPath, OpenedSource opened) {
    closeStreamingAudio();
    if (!audioEngine_) return;

    if (!opened.source) opened = openSource(resolvedPath);
    if (!opened.source || !opened.backend || !opened.backend->makeAudioDecoder) return;

    const uint32_t engineRate = static_cast<uint32_t>(audioEngine_->sampleRate());
    const std::vector<bro::video::TrackInfo> tracks = opened.source->tracks();
    for (const auto& t : tracks) {
        if (t.kind != bro::video::TrackKind::Audio) continue;
        auto decoder = opened.backend->makeAudioDecoder(t);
        if (!decoder) continue;
        audioReader_ = bro::video::AudioReader::open(std::move(opened.source), std::move(decoder), t, engineRate, kMaxStreamChannels);
        break;
    }
    if (!audioReader_ || !createAudioRing()) {
        audioReader_.reset();
        return;
    }
    updateClockSelection();

    // Prime the ring so the first play() starts on sound, not on silence.
    pumpStreamingAudio();
    LOG_INFO("video: audio streaming (%u ch @ %u Hz, %.0f ms ring)",
             audioReader_->channels(), audioReader_->sampleRate(), kAudioBufferSeconds * 2000.0);
}

// The live stream the reader's sound goes into, held until play(): left
// running with nothing pushed yet it would only count underruns.
bool ElVideo::createAudioRing() {
    const int ringFrames = static_cast<int>(audioReader_->sampleRate() * (kAudioBufferSeconds * 2));
    audioStreamId_ = audioEngine_->createStream(static_cast<int>(audioReader_->channels()), ringFrames);
    if (audioStreamId_ < 0) return false;
    audioEngine_->setPlaybackPlaying(audioStreamId_, false);
    applyAudioVolume();
    audioEngine_->setPlaybackRate(audioStreamId_, static_cast<float>(playbackRate_));
    return true;
}

void ElVideo::closeStreamingAudio() {
    if (audioEngine_ && audioStreamId_ >= 0) audioEngine_->closeStream(audioStreamId_);
    audioStreamId_ = -1;
    audioReader_.reset();
    audioSeekPending_ = -1.0;
    dropAudioGate();
    updateClockSelection();
}

// AUDIO THREAD FEED POINT:
// Top the ring back up to kAudioBufferSeconds. Called once per frame from
// pumpEvents() on the main UI thread, which decodes and pushes into the
// broaudio stream's ring; the audio device's thread takes from it.
void ElVideo::pumpStreamingAudio() {
    if (!audioEngine_ || audioStreamId_ < 0 || !audioReader_) return;

    auto stats = audioEngine_->getStreamStats(audioStreamId_);
    if (!stats.valid) return;

    const int64_t target = static_cast<int64_t>(audioReader_->sampleRate() * kAudioBufferSeconds);
    int64_t buffered = static_cast<int64_t>(stats.bufferedFrames);

    std::vector<float> samples;
    while (buffered < target) {
        const auto got = audioReader_->read(samples);
        // Nothing to take yet, and this is the UI thread: come back next frame
        // rather than standing here while a source makes the block.
        if (got == bro::video::AudioReader::Got::NotYet) break;
        // Past the end of the sound the picture may go on, by the clock this
        // stream drives: silence keeps it going.
        if (got == bro::video::AudioReader::Got::End)
            samples.assign(static_cast<size_t>(target - buffered) * audioReader_->channels(), 0.0f);
        const int pushed = audioEngine_->pushStreamSamples(
            audioStreamId_, samples.data(), static_cast<int>(samples.size()));
        if (pushed <= 0) break;
        buffered += pushed;
    }
}

// Seek: drop everything queued and re-anchor the decoder at the new position.
// The ring has no seek of its own, so it is torn down and rebuilt — cheaper
// than it sounds, and the alternative is half a second of stale audio.
// `seekPicture` false: the picture is there already (a loop's next round).
void ElVideo::restartStreamingAudio(double fromSeconds, bool seekPicture) {
    if (!audioEngine_ || audioStreamId_ < 0 || !audioReader_) return;

    const bool wasPlaying = pipeline_ && pipeline_->isPlaying();
    audioEngine_->closeStream(audioStreamId_);
    audioStreamId_ = -1;

    audioReader_->seek(static_cast<bro::video::TimeNs>(fromSeconds * 1e9));
    if (!createAudioRing()) return;

    updateClockSelection();
    if (pipeline_ && seekPicture) {
        pipeline_->seekTo(static_cast<bro::video::TimeNs>(fromSeconds * 1e9));
    }

    pumpStreamingAudio();
    // Held until the picture has caught up with the seek — see `armAudio`. The
    // ring is full and waiting either way, so what this costs is the wait and
    // not a gap in the sound.
    if (wasPlaying) armAudio(fromSeconds);
}

void ElVideo::stopAudioPlayback() {
    // Halted, not destroyed: play() after ended has to be able to resume it,
    // and a seek rebuilds it anyway.
    if (audioEngine_ && audioStreamId_ >= 0) audioEngine_->setPlaybackPlaying(audioStreamId_, false);
}

// ── The sound waits for the picture ────────────────────────────────────────
//
// **Audio comes back from a seek at once and the picture does not.** Every audio
// packet is a keyframe and the decode is around a hundred times realtime, so the
// ring is refilled at the target in a few milliseconds; the picture has to open,
// seek and decode forward from the keyframe before the target, on the worker.
// Started together, those are not together at all — and the deficit is never
// given back, because a pipeline that is behind is already running flat out.
// Measured on a six-hour 1440p60 AV1 recording decoded in software, which is
// about realtime: the picture ran roughly half a second behind the sound after a
// click at the three-hour mark, and less earlier in the file — the shape of a
// deficit that is however long the chase took and is then kept for ever. The
// ring's own half second of pre-fill (kAudioBufferSeconds) is part of that lead.
//
// So the sound is held until the picture is there, and the two start from the
// same instant. `decodedThrough` is the pipeline's own answer and is about a
// picture having been *made*, not shown — an element nobody is drawing (hidden
// behind another stage) would otherwise never open its gate and never make a
// sound. While the gate is shut the audio-slaved clock does not move, because a
// stream that is not playing has played no frames (AudioSlavedClock::
// readingLocked) — which is the same rule an underrun already follows, applied
// at the start rather than in the middle.
//
// A file with no video track is not gated: there is nothing to wait for, and
// `decodedThrough` says so.

void ElVideo::armAudio(double fromSeconds) {
    audioGateAt_ = fromSeconds > 0.0 ? fromSeconds : 0.0;
    // Tried at once, so that the ordinary case — a resume where the picture
    // already is — starts the sound inside the press rather than a frame later.
    openAudioGate();
}

void ElVideo::openAudioGate() {
    if (audioGateAt_ < 0.0) return;
    if (!audioEngine_ || !pipeline_) { dropAudioGate(); return; }
    // Paused between arming and opening: there is nothing to start, and the
    // next play() arms it again from wherever the playhead then is.
    if (!pipeline_->isPlaying()) { dropAudioGate(); return; }

    const double at = audioGateAt_;
    if (!pipeline_->decodedThrough(static_cast<bro::video::TimeNs>(at * 1e9))) return;
    dropAudioGate();

    if (audioStreamId_ < 0) return;
    // Topped up first: starting a drained ring emits silence and counts it
    // as underrun, which is exactly the "first second is missing" bug.
    pumpStreamingAudio();
    audioEngine_->setPlaybackPlaying(audioStreamId_, true);
}

void ElVideo::play() {
    if (live_) {
        if (!live_->over && !live_->playing) live_->playing = pendingPlaying_ = true;
        return;
    }
    if (!pipeline_) {
        playWhenHere_ = isFetching();
        return;
    }
    if (held_) return;   // it goes on by itself
    // Over, it starts again.
    if (isEnded() && !pipeline_->isPlaying()) seekTo(0.0);
    if (!pipeline_->isPlaying()) pendingPlaying_ = true;
    pipeline_->play();
    if (audioStreamId_ >= 0 && audioEngine_) {
        // Pay for any seeks made while paused, once, here. It arms the gate
        // itself, from the position it is putting the sound at.
        if (audioSeekPending_ >= 0.0) {
            const double at = audioSeekPending_;
            audioSeekPending_ = -1.0;
            restartStreamingAudio(at);
            return;
        }
        pumpStreamingAudio();
        armAudio(currentTime());
        return;
    }
    armAudio(currentTime());
}
void ElVideo::pause() {
    playWhenHere_ = pendingPlaying_ = held_ = false;
    if (live_) live_->playing = false;
    if (pipeline_) pipeline_->pause();
    // Nothing is waiting for a picture any more. A play() after this arms it
    // again from wherever the playhead is by then.
    dropAudioGate();
    stopAudioPlayback();
}
bool ElVideo::isPlaying() const {
    if (live_) return live_->playing;
    return pipeline_ ? held_ || pipeline_->isPlaying() : playWhenHere_;
}

// `settleAt` and not `advanceTo`: an element's seek is a question somebody
// asked, and the documented answer is the frame the instant falls inside, read
// back off `currentTime` on the line after the assignment. `advanceTo` shows
// whatever the worker has handed over, which for a seek posted one statement
// earlier is nothing at all — so the position read back was the number that had
// just been assigned, and the picture was still the one from before the seek
// until some later frame happened to collect it.
//
// This is the same trade a frame step already makes and for the same reason:
// the decode has to happen before there is an answer, so the caller either
// waits for it or is told something untrue. A drag is dozens of these a second
// and pays for exactly the pictures it displays; what it does NOT pay for is
// the audio ring, which `reanchorAudio` still defers while paused.
void ElVideo::seekTo(double seconds) {
    if (stream_ && !seekStream(seconds)) return;
    if (!pipeline_ || !std::isfinite(seconds)) return;
    seconds = std::max(0.0, seconds);
    if (duration() > 0.0) seconds = std::min(seconds, duration());
    auto ns = static_cast<bro::video::TimeNs>(seconds * 1e9);
    const bool deferAudio = !pipeline_->isPlaying();
    pipeline_->seekTo(ns);
    pipeline_->settleAt(ns);
    reanchorAudio(seconds, deferAudio);
}

double ElVideo::fastSeek(double seconds) {
    if (stream_ && !seekStream(seconds)) return currentTime();
    if (!pipeline_ || !std::isfinite(seconds)) return currentTime();
    seconds = std::max(0.0, seconds);
    if (duration() > 0.0) seconds = std::min(seconds, duration());
    const bool deferAudio = !pipeline_->isPlaying();
    const auto landed = pipeline_->seekNear(static_cast<bro::video::TimeNs>(seconds * 1e9));
    const double at = landed / 1e9;
    reanchorAudio(at, deferAudio);
    return at;
}

int ElVideo::stepFrame(int frames) {
    if (!pipeline_ || frames == 0) return 0;
    const bool deferAudio = !pipeline_->isPlaying();
    const int dir = frames > 0 ? 1 : -1;
    const int64_t want = frames > 0 ? frames : -static_cast<int64_t>(frames);
    int64_t done = 0;
    while (done < want && pipeline_->stepFrame(dir)) ++done;
    if (done > 0) reanchorAudio(currentTime(), deferAudio);
    return static_cast<int>(done);
}

// Shared tail of every deliberate jump in the timeline.
void ElVideo::reanchorAudio(double seconds, bool deferAudio, bool seekPicture) {
    // Seek can move playback away from the end; let ended fire again if the
    // stream is re-played past its tail, and force the next timeupdate.
    endedFired_ = false;
    lastTimeUpdateSec_ = -1.0;
    // Tearing down and refilling the audio ring costs more than a short step
    // is worth. While paused nothing is being heard, so the ring does not have
    // to be rebuilt at all — just remember where it owes us and re-anchor on
    // the next play(). This is what makes scrubbing cheap: dragging a playhead
    // is dozens of seeks a second, and each one was tearing down an audio
    // stream and decoding half a second of sound nobody would hear.
    // Whichever route, a jump is a jump: nothing that was waiting for the
    // picture at the position being left may open on this one.
    dropAudioGate();
    if (audioStreamId_ >= 0) {
        if (deferAudio) audioSeekPending_ = seconds;
        else restartStreamingAudio(seconds, seekPicture);
    }
}

double ElVideo::currentTime() const {
    if (live_) return live_->time;
    return pipeline_ ? pipeline_->currentPts() / 1e9 : startAt_;
}

double ElVideo::frameRate() const {
    return pipeline_ ? pipeline_->frameRate() : 0.0;
}

double ElVideo::duration() const {
    if (live_) return std::numeric_limits<double>::infinity();
    if (stream_) return streamDuration();
    return pipeline_ ? pipeline_->durationNs() / 1e9 : 0.0;
}

// "There is something to present." With a picture that is a decoded frame;
// with no video track there never will be one, and the file is ready as soon
// as it is open — otherwise a sound-only source would sit at readyState 1 and
// never fire canplaythrough or ended.
bool ElVideo::isReady() const {
    if (live_) return live_->known && (!live_->video || live_->picture);
    return pipeline_ && (pipeline_->hasFrame() || !pipeline_->hasVideo());
}

// "Is the media resource over?" — which is not the question the pipeline
// answers. Its EOS flag is the demuxer having no more packets and the decoder
// having been drained: the PICTURES have run out. That was taken for the whole
// answer for as long as every file's picture and its sound ended together, and
// they do not. Measured: one second of h264 over six seconds of aac fired
// 'ended' at 0.96 s and paused the element, so five seconds of sound were never
// heard.
//
// So pictures running out is necessary and not sufficient — the clock has to
// have reached the end of the resource too. The CLOCK, and not currentTime():
// the last picture's timestamp falls one presentation interval short of the
// declared duration by construction, so gating on that is a file that never
// ends. That is why this used to be the raw EOS flag and why the fix is not
// simply "compare t to duration".
//
// A resource that does not say how long it is keeps the old rule, because there
// is no end for a clock to reach: a live source, and a single picture, whose
// length libavformat genuinely reports as zero. One picture is no time at all,
// and an element showing it with duration 0 and ended true at position 0 is
// what the HTMLMediaElement contract says about a resource whose end is its
// beginning — not a gap to be papered over with an invented length.
bool ElVideo::isEnded() const {
    if (live_) return live_->over;
    if (!pipeline_ || !pipeline_->isEnded()) return false;
    if (endedFired_ && !pipeline_->isPlaying()) return true;   // over until it is sought or played
    const auto durationNs = pipeline_->durationNs();
    if (durationNs <= 0) return true;
    // The clock reaching the length is the better test — it lets the last
    // picture stand for its own length rather than the resource ending on it.
    // But it is not always able to answer: an audio-slaved clock stops when the
    // sound does, and the sound of a file stops with the file, so waiting for it
    // to pass the length is waiting for something that has already happened. So
    // the last picture there is having been shown ends it too. `isEnded()` above
    // is the half that says nothing more is coming; this is the half that says
    // it has been seen.
    if (pipeline_->clockNs() >= durationNs) return true;
    if (!pipeline_->hasVideo()) return false;
    // A clock that will reach the length is waited for: the last picture is due
    // its time as any other is, and a loop would cut it short.
    if (pipeline_->isPlaying() && pipeline_->clock()->runsPastEnd()) return false;
    const double fps = pipeline_->frameRate();
    const auto frame = fps > 0.0 ? static_cast<bro::video::TimeNs>(1e9 / fps) : 0;
    if (pipeline_->shownPts() + frame >= durationNs) return true;
    // The sound goes on after the last picture. A length it falls just short of
    // is reached where it stops.
    return pipeline_->clockStopped() && pipeline_->currentPts() + frame >= durationNs;
}

bool ElVideo::isSeeking() const {
    return pipeline_ && pipeline_->isSeeking();
}

void ElVideo::setVolume(double v) {
    if (!std::isfinite(v)) return;
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    if (volume_ == v) return;
    volume_ = v;
    applyAudioVolume();
}

void ElVideo::updateClockSelection() {
    if (!pipeline_) return;
    if (muted_ || !audioEngine_ || audioStreamId_ < 0) {
        pipeline_->setClock(std::make_unique<bro::video::FileClock>());
        return;
    }
    pipeline_->setClock(std::make_unique<bro::video::AudioSlavedClock>(
        audioReader_->sampleRate(),
        // Negative for "the stream cannot say", never 0 — a paused stream
        // answers with nothing and 0 is a count. See AudioPositionProvider.
        [eng = audioEngine_, id = audioStreamId_]() -> int64_t {
            const auto stats = eng->getStreamStats(id);
            return stats.valid ? static_cast<int64_t>(stats.playedFrames) : -1;
        }));
}

void ElVideo::setMuted(bool m) {
    if (muted_ == m) return;
    muted_ = m;
    applyAudioVolume();
    updateClockSelection();
}

void ElVideo::setPlaybackRate(double r) {
    if (!std::isfinite(r)) return;
    if (r <= 0.0) r = 1.0;
    playbackRate_ = r;
    if (pipeline_) pipeline_->setRate(r);
    if (audioEngine_ && audioStreamId_ >= 0) audioEngine_->setPlaybackRate(audioStreamId_, static_cast<float>(r));
}

const std::shared_ptr<broaudio::MediaElementOutput>& ElVideo::graphOutput() {
    if (!graph_) graph_ = std::make_shared<broaudio::MediaElementOutput>();
    return graph_;
}

void ElVideo::applyAudioVolume() {
    if (graph_) {
        graphGain_ = graph_->gain;
        graphPan_ = graph_->pan;
        graphBus_ = graph_->bus;
    }
    if (live_)
        for (const auto& sound : live_->sounds)
            sound->setLevel(muted_ ? 0.0f : static_cast<float>(volume_) * graphGain_, graphPan_, graphBus_);
    if (!audioEngine_ || audioStreamId_ < 0) return;
    audioEngine_->setPlaybackGain(audioStreamId_, muted_ ? 0.0f : static_cast<float>(volume_) * graphGain_);
    if (graph_) {
        audioEngine_->setPlaybackPan(audioStreamId_, graphPan_);
        audioEngine_->setPlaybackBus(audioStreamId_, graphBus_);
    }
}

void ElVideo::getContentSize(float& w, float& h) {
    w = static_cast<float>(intrinsicWidth_);
    h = static_cast<float>(intrinsicHeight_);
}

void ElVideo::draw(render::Renderer* renderer,
                   dom::Element* elem,
                   const htmlayout::layout::LayoutBox& box,
                   float offsetX, float offsetY,
                   const std::string& objectFit) {
    if (!renderer || !elem) return;

    const float x = box.contentRect.x + offsetX;
    const float y = box.contentRect.y + offsetY;
    const float w = box.contentRect.width;
    const float h = box.contentRect.height;

    if (live_) return drawLive(renderer, x, y, w, h, objectFit);
    if (!pipeline_) {
        renderer->fillRect(x, y, w, h, cfromColor8({0, 0, 0, 255}));
        return;
    }

    // Pull frames up to the current clock time. Paused state is tracked
    // by the pipeline's FileClock, which freezes nowNs() between
    // pause() and play().
    // A sound-only file has nothing to decode here, and its clock is walked
    // from pumpEvents() on the main thread instead — so it keeps time even
    // while the element is not being drawn, which is the whole of what a
    // pictureless <video> is.
    auto callerLock = pipeline_->lockCaller();
    if (pipeline_->hasVideo()) pipeline_->advance();
    // DrawTraversal records into RecordingRenderer on the main thread, and
    // pumpEvents() runs on the main thread as well. Keep callerLock around
    // advance() + taking the frame so that both are of one moment.

    // On the GPU from its decoding on, or its planes.
    const auto& onDevice = pipeline_->currentDevicePicture();
    std::shared_ptr<const void> now = onDevice;
    if (!now) now = pipeline_->currentI420();
    if (pipeline_->hasFrame() && now) {
        const int frameW = pipeline_->frameWidth();
        const int frameH = pipeline_->frameHeight();
        if (drawnFrame_ != now) {
            drawnFrame_ = now;
            drawnPicture_ = onDevice ? gfx::Image::video(onDevice)
                                     : gfx::Image::video(pipeline_->currentI420()->data(), frameW, frameH, pipeline_->currentColour(), now);
        }

        // The picture is fitted at the size it is *shown*, which is the
        // decoded frame size swapped at a quarter turn. Fitting at the frame's
        // own size would letterbox a portrait clip as though it were
        // landscape.
        const float fw = static_cast<float>(pipeline_->displayWidth());
        const float fh = static_cast<float>(pipeline_->displayHeight());

        float dx = x, dy = y, dw = w, dh = h;
        bool needClip = false;
        if (objectFit != "fill" && fw > 0 && fh > 0) {
            float scale = 1.0f;
            if (objectFit == "contain")          scale = std::min(w / fw, h / fh);
            else if (objectFit == "cover")       scale = std::max(w / fw, h / fh);
            else if (objectFit == "none")        scale = 1.0f;
            else if (objectFit == "scale-down")  scale = std::min(1.0f, std::min(w / fw, h / fh));
            dw = fw * scale;
            dh = fh * scale;
            // object-position is not plumbed through yet; centre, which is
            // its default and what a viewport wants anyway.
            dx = x + (w - dw) * 0.5f;
            dy = y + (h - dh) * 0.5f;
            // Letterbox bars, and the backdrop for a cover crop.
            renderer->fillRect(x, y, w, h, cfromColor8({0, 0, 0, 255}));
            // cover and none can spill outside the content box.
            needClip = (dw > w + 0.5f) || (dh > h + 0.5f) ||
                       dx < x - 0.5f || dy < y - 0.5f;
        }

        if (needClip) { renderer->save(); renderer->setClip(x, y, w, h); }

        // Rotation is a transform on the quad, never a pass over the pixels:
        // turning a 1080p frame every frame is a copy nobody can afford, and
        // the renderer already has the matrix. The clip above is set first and
        // deliberately outside it — it is the element's box, in the page's
        // coordinates, and rotating it would crop the picture at an angle.
        const int rot = pipeline_->rotationDegrees();
        const float srcW = static_cast<float>(frameW);
        const float srcH = static_cast<float>(frameH);
        if (rot != 0) {
            const float cx = dx + dw * 0.5f;
            const float cy = dy + dh * 0.5f;
            // Inside the rotated frame the picture is back on the buffer's own
            // axes, so a quarter turn draws into the destination rect with its
            // sides swapped, centred on the same point.
            const bool quarter = (rot == 90 || rot == 270);
            const float bw = quarter ? dh : dw;
            const float bh = quarter ? dw : dh;
            renderer->save();
            renderer->translate(cx, cy);
            renderer->rotate(static_cast<float>(rot));
            renderer->drawPicture(drawnPicture_, 0.0f, 0.0f, srcW, srcH,
                                       -bw * 0.5f, -bh * 0.5f, bw, bh);
            renderer->restore();
        } else {
            renderer->drawPicture(drawnPicture_, 0.0f, 0.0f, srcW, srcH,
                                       dx, dy, dw, dh);
        }
        if (needClip) renderer->restore();
    } else {
        renderer->fillRect(x, y, w, h, cfromColor8({0, 0, 0, 255}));
    }
}

bool ElVideo::takeFirstPicture() {
    return pipeline_ && pipeline_->hasVideo() && !pipeline_->hasFrame() && pipeline_->advance();
}

void ElVideo::advancePipeline() {
    if (pipeline_) {
        if (!held_) pipeline_->flush();
        pipeline_->advance();
    }
}

const uint8_t* ElVideo::currentFrameRgba(int* outW, int* outH) {
    if (live_) {
        if (!live_->picture) return nullptr;
        if (live_->rgba.empty()) live_->rgba = bro::video::pictureRgba(*live_->picture);
        if (outW) *outW = live_->picture->width;
        if (outH) *outH = live_->picture->height;
        return live_->rgba.data();
    }
    if (pipeline_) {
        if (!pipeline_->hasFrame() || pipeline_->currentRgba().empty()) {
            pipeline_->flush();
            pipeline_->advance();
        }
        if (pipeline_->hasFrame() && !pipeline_->currentRgba().empty()) {
            if (outW) *outW = pipeline_->frameWidth();
            if (outH) *outH = pipeline_->frameHeight();
            return pipeline_->currentRgba().data();
        }
    }
    return nullptr;
}

void ElVideo::pumpEvents(bool advanceClock) {
    const std::shared_ptr<bool> alive = alive_;
    // The load algorithm's own events, which come with or without a pipeline:
    // `emptied` for the resource it dropped, `error` for one it could not open.
    if (elem_ && pendingEmptied_) {
        pendingEmptied_ = false;
        dom::Event evt("emptied", false, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(elem_, evt);
        if (!*alive) return;
    }
    if (elem_ && pendingLoadStart_) {
        pendingLoadStart_ = false;
        dom::Event evt("loadstart", false, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(elem_, evt);
        if (!*alive) return;
    }
    if (fetch_.valid() && fetch_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const bool play = playWhenHere_;
        file_ = fetch_.get();
        if (openFile(file_->path) && play) this->play();
        playWhenHere_ = false;
    }
    if (stream_ && !pumpStream()) return;
    if (elem_ && pendingError_) {
        pendingError_ = false;
        dom::Event evt("error", false, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(elem_, evt);
        if (!*alive) return;
    }
    if (live_) return pumpLive();
    if (!pipeline_) return;
    if (graph_ && (graph_->gain != graphGain_ || graph_->pan != graphPan_ || graph_->bus != graphBus_)) {
        applyAudioVolume();
    }
    // Keep the audio ring ahead of the mixer. Deliberately before the jsCtx_
    // guard: a document with no JS listeners still has to make sound.
    pumpStreamingAudio();
    // And start it once the picture it is waiting for has been made — see
    // `armAudio`. Here because this is the one call this element gets per frame
    // on the main thread; the picture arrives on the worker and says nothing.
    openAudioGate();
    // With no picture nothing drives the clock from the draw path — there is
    // no frame to decode and draw() bows out — so walk it here. Safe on this
    // thread precisely because the raster side is not touching it.
    if (advanceClock && !pipeline_->hasVideo()) pipeline_->advance();
    if (!elem_) return;

    auto fire = [&](const char* type) -> bool {
        dom::Event evt(type, false, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(elem_, evt);
        return *alive && pipeline_ != nullptr && elem_ != nullptr;
    };

    if (pendingLoadedMetadata_) {
        pendingLoadedMetadata_ = false;
        if (!fire("loadedmetadata")) return;
        const double dur = duration();
        if (dur != lastDurationSec_) {
            lastDurationSec_ = dur;
            if (!fire("durationchange")) return;
        }
    }

    if (pendingCanPlayThrough_ && !pendingLoadedMetadata_ && isReady()) {
        pendingCanPlayThrough_ = false;
        for (const char* type : {"loadeddata", "canplay", "canplaythrough"})
            if (!fire(type)) return;
        if (elem_->hasAttribute("autoplay") && !pipeline_->isPlaying()) {
            play();
            if (!fire("play")) return;
        }
    }
    if (pendingPlaying_ && isReady()) {
        pendingPlaying_ = waiting_ = false;
        if (!fire("playing")) return;
    }

    const double t = currentTime();

    if (pipeline_->isPlaying() && !pipeline_->isEnded() && pipeline_->hasVideo()) {
        const bool hasFrame = pipeline_->hasFrame();
        if (!hasFrame && !waiting_) {
            waiting_ = true;
            if (!fire("waiting")) return;
        } else if (hasFrame && waiting_) {
            waiting_ = false;
            if (!fire("playing")) return;
        }
    } else if (waiting_ && !pipeline_->isPlaying()) {
        waiting_ = false;
    }

    if (pipeline_->isPlaying() || lastTimeUpdateSec_ < 0.0) {
        if (lastTimeUpdateSec_ < 0.0 ||
            std::fabs(t - lastTimeUpdateSec_) >= kTimeUpdateIntervalSec) {
            lastTimeUpdateSec_ = t;
            if (!fire("timeupdate")) return;
        }
    }

    // Told before the end, for the worker to go on into the next round.
    const bool looping = loop_ || elem_->hasAttribute("loop");
    pipeline_->setLooping(looping);
    if (!endedFired_ && isEnded() && isReady()) {
        endedFired_ = true;
        if (looping) {
            pipeline_->play();
            if (pipeline_->loopBack(audioStreamId_ < 0)) reanchorAudio(0.0, false, false);
            else seekTo(0.0);
        } else {
            const bool was = pipeline_->isPlaying();
            pipeline_->pause();
            stopAudioPlayback();
            lastTimeUpdateSec_ = currentTime();
            if (!fire("timeupdate")) return;
            if (was && !fire("pause")) return;
            fire("ended");
        }
    }
}

} // namespace bro::layout
