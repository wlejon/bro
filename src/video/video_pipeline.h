#pragma once

#include "video/audio_decoder.h"
#include "video/frame_queue.h"
#include "video/media_backend.h"
#include "video/media_clock.h"
#include "video/media_source.h"
#include "video/video_decoder.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bro::video {

// Owns a demuxer, a video decoder, optionally an audio decoder, and a
// clock. Glues them into something a UI element can drive with a single
// call per rendered frame.
//
// Demux + decode runs on a per-pipeline worker thread. Decoded frames are
// handed back through a bounded queue (SpscRing).
//
// AUDIO THREAD FEED POINT DOCUMENTATION:
// Demux + decode for video runs on VideoPipeline's dedicated per-pipeline worker thread.
// Video decoded frames are handed back to the caller/render thread via a bounded SpscRing queue.
// Audio playback, when streaming via ElVideo::pumpStreamingAudio(), is fed from a second
// dedicated MediaSource on the main UI thread into the broaudio stream ring.
// The audio output device thread consumes samples directly from the broaudio stream ring.
class VideoPipeline {
public:
    VideoPipeline();
    ~VideoPipeline();

    // Open a media file through the registered backends. Returns false only
    // when nothing in it can be decoded: a file with no video track is opened
    // and plays as sound, with no picture, and a file whose audio codec is
    // unsupported plays silently.
    bool open(const std::string& path);
    // The one video track the next open() takes, by its id; 0 for the first
    // that can be decoded.
    void preferVideo(uint32_t id) { wantedVideo_ = id; }
    /// What the file has, and which of it was taken (0 for none).
    const std::vector<TrackInfo>& tracks() const { return tracks_; }
    uint32_t videoTrack() const { return videoTrackId_; }
    uint32_t audioTrack() const { return audioTrackId_; }

    void play();
    void pause();
    bool isPlaying() const;

    // Post a seek to the worker thread, which decodes to the target; waits for
    // nothing. The picture shown stays until an advance finds the target's
    // there (`isLanding` until then), and a free-running clock goes on from the
    // target at that moment. A later seek replaces one that has not landed.
    void seekTo(TimeNs pts);

    // The same to the keyframe at or before `pts`, without decoding on to `pts`
    // itself: one picture rather than a GOP. Where that is, `currentPts` says
    // once it has landed. What `HTMLMediaElement.fastSeek` is.
    void seekNear(TimeNs pts);
    bool isLanding() const { return landing_.load(std::memory_order_relaxed); }

    // Playing round and round. While it is on, the worker that has read the file
    // to its end goes on from the start, as far ahead of the screen as anywhere
    // else in the file, and what it makes waits in the ring until `loopBack`.
    // Turned off, or after a seek, those pictures are never shown.
    void setLooping(bool on);
    // From the end of the media back to its start, taking up the pictures made
    // ahead. Waits for the first of them if the worker has not got to it. False,
    // with nothing done, when there is no next round to take up (not looping,
    // not at the end, no length, no picture in it): then it is a `seekTo(0)`.
    // `carry`: what the clock has run past the end is taken into the new round;
    // not for a file whose sound begins again from its first sample.
    bool loopBack(bool carry);

    // Move exactly one picture forward (direction > 0) or back (direction < 0).
    // Blocks/synchronizes until exact frame step is complete.
    bool stepFrame(int direction);

    void setRate(double rate);

    // Called by the render path. Adopts decoded frames up to `nowNs` from worker queue.
    // Never decodes on caller thread. Returns true if displayed frame changed.
    bool advanceTo(TimeNs nowNs);

    // Convenience: advance based on pipeline's FileClock.
    bool advance();

    // The picture at `nowNs`, WAITED FOR. Same landing rule as advanceTo — the
    // last picture at or before the instant — and the same answer every run.
    //
    // advanceTo is the render path: it shows whatever the worker has handed
    // over, because a thread that draws must never wait for a decode. A
    // consumer that is not a screen wants the opposite and can afford it: a
    // suite comparing two renders frame for frame, a still pulled out of a
    // file. Before the decode moved off this thread, advanceTo *was* both, and
    // every such caller silently became "whatever had arrived" — which is a
    // comparison of two files at two different frames, and reads as twenty
    // decibels of disagreement about an edit that is in fact identical.
    bool settleAt(TimeNs nowNs);

    // Headless determinism, and the ONLY call on this class that is allowed to
    // wait for the worker. Blocks until the pictures the pipeline has been
    // asked for — the pending seek's target, and the position its clock has
    // reached — have been handed over, so `currentPts` and `currentRgba` are
    // observable on the line after the ask.
    //
    // Called per frame from Engine::pumpVideoEvents in HEADLESS mode only —
    // engine.cpp gates it on DisplayMode::Headless and reaches here through
    // ElVideo::advancePipeline, whose own header says the windowed engine must
    // not call it — and from tests; the windowed path draws whatever has
    // arrived and never blocks. A headless run fast-forwards its clock, so
    // without this the decode a frame needs has had a few real milliseconds to
    // happen and the picture simply stands still — which is what a headless
    // suite measures as a six-second stall.
    //
    // `through` is an instant the caller is about to ask about; the wait is for
    // whichever of it, the pending seek's target and the clock is furthest on.
    void flush(TimeNs through = -1);

    /// The picture shown now as it was decoded, for a renderer to convert on
    /// the GPU: the Y plane, then U and V at half size, rows packed. Null until
    /// there is one; a new picture is a new buffer and this one is never
    /// written again.
    const std::shared_ptr<const std::vector<uint8_t>>& currentI420();
    /// The same picture where the GPU decoded it, for a renderer to draw from
    /// there; null when the CPU did. currentI420() of one brings it back, which
    /// waits for the GPU.
    const std::shared_ptr<const util::DevicePicture>& currentDevicePicture() const { return shownDevice_; }
    const util::YuvColour& currentColour() const { return shownColour_; }
    /// The same picture as RGBA8, converted here on the CPU when it is first
    /// asked for: for a canvas or WebGL, which read the pixels.
    const std::vector<uint8_t>& currentRgba();
    int frameWidth() const { return frameW_; }
    int frameHeight() const { return frameH_; }
    int rotationDegrees() const { return rotation_; }
    int displayWidth() const { return quarterTurned() ? frameH_ : frameW_; }
    int displayHeight() const { return quarterTurned() ? frameW_ : frameH_; }

    /// There is a picture to show: while a seek is under way, the one before it.
    bool hasFrame() const {
        std::lock_guard<std::recursive_mutex> lk(callerMu_);
        return cur_.valid || !staged_.empty() || shown_ || shownDevice_;
    }
    /// Acquire caller-side lock across advance() + currentI420() when draw()
    /// runs on the raster thread concurrently with main-thread seek/pump.
    std::unique_lock<std::recursive_mutex> lockCaller() const {
        return std::unique_lock<std::recursive_mutex>(callerMu_);
    }
    TimeNs durationNs() const { return duration_; }
    /// For a source whose length changes as it is played (a page's stream).
    void setDurationNs(TimeNs length) { duration_ = length; }
    TimeNs clockNs() const { return clock_ ? clock_->nowNs() : 0; }
    MediaClock* clock() const { return clock_.get(); }
    void setClock(std::unique_ptr<MediaClock> clock);
    bool hasVideo() const { return vdec_ != nullptr; }

    TimeNs currentPts() const;
    // The timestamp of the picture being shown (currentPts() goes on with the
    // clock once the pictures have run out).
    TimeNs shownPts() const;
    // Playing, and yet the clock has stood still for a while: the sound it
    // follows has run out.
    bool clockStopped() const;
    double frameRate() const { return frameRate_; }
    bool isEnded() const;

    /// Pictures since the file was opened: those shown, and those whose time
    /// had passed, as it played, before anything asked for them.
    struct Counts {
        uint64_t shown = 0, dropped = 0;
    };
    Counts counts() const {
        std::lock_guard<std::recursive_mutex> lk(callerMu_);
        return counts_;
    }
    /// Go on from those of a pipeline this one replaces.
    void addCounts(Counts of) {
        std::lock_guard<std::recursive_mutex> lk(callerMu_);
        counts_.shown += of.shown;
        counts_.dropped += of.dropped;
    }
    /// How long the picture shown took, from its packet's going into the
    /// decoder to its coming out; negative when that is not known.
    TimeNs shownTook() const {
        std::lock_guard<std::recursive_mutex> lk(callerMu_);
        return shownTook_;
    }

    // Is there a picture for `pts` — decoded, on hand, and not waiting behind a
    // seek? Callable from any thread.
    //
    // **The question a caller asks when it is holding something else back until
    // the picture is there**, which is ElVideo's audio preroll gate and nothing
    // else so far. Neither of the two obvious substitutes answers it.
    // `currentPts()` reports where the pipeline was *asked* to be while a seek
    // is in flight, which is the opposite of what a gate needs — it would open
    // on the promise. `hasFrame()` is true for a seek that has not landed, for
    // the same reason.
    //
    // Deliberately about what has been *made* rather than what has been shown:
    // `cur_` is placed by the render path, so an element that is not being drawn
    // — hidden behind another stage, or a preview taken off the canvas — would
    // never open a gate that waited for it, and the sound would never start.
    // Decoded is the honest reading of "there is a picture for that moment".
    bool decodedThrough(TimeNs pts) const;

    AudioDecoder* audioDecoder() const { return adec_.get(); }
    uint32_t audioSampleRate() const { return audioRate_; }
    uint32_t audioChannels() const { return audioChannels_; }

private:
    struct Picture {
        std::vector<uint8_t> yuv;
        std::shared_ptr<const util::DevicePicture> device;   // instead of those
        int w = 0;
        int h = 0;
        TimeNs pts = -1;
        TimeNs took = -1;   // shownTook()
        bool valid = false;
        util::YuvColour colour;
        // Which stretch of playing this picture belongs to, stamped by the
        // worker. See `epoch_`.
        uint64_t epoch = 0;
    };

    void startWorker();
    void stopWorker();
    void workerLoop();

    bool pumpOneWorker(bool* changed);
    bool collectFramesWorker();
    void performWorkerSeek(TimeNs target, bool near, uint64_t epoch);
    void beginNextRound();
    bool isOver() const;
    bool allHandedOver() const;
    void postSeek(TimeNs pts, bool near);
    void drainThrough(TimeNs pts, std::chrono::milliseconds budget);
    void allowDecodeThrough(TimeNs from);
    bool presentNext(TimeNs at);
    TimeNs leadNs() const;
    TimeNs frameIntervalNs() const;
    void stage(Picture&& p);
    void storeFrame(Picture& dst, const VideoFrame& frame);
    void show();

    bool popCurrent(Picture& out);
    Picture takePictureWorker();
    void recycleWorker(Picture&& p);
    void recycleCaller(Picture&& p);

    bool quarterTurned() const { return rotation_ == 90 || rotation_ == 270; }
    bool adoptSource(const MediaBackend& backend, std::unique_ptr<MediaSource> source);

    std::unique_ptr<MediaSource> source_;
    std::unique_ptr<VideoDecoder> vdec_;
    std::unique_ptr<AudioDecoder> adec_;
    std::unique_ptr<MediaClock> clock_;

    std::vector<TrackInfo> tracks_;
    uint32_t wantedVideo_ = 0;
    uint32_t videoTrackId_ = 0;
    uint32_t audioTrackId_ = 0;
    uint32_t audioRate_ = 0;
    uint32_t audioChannels_ = 0;
    std::atomic<TimeNs> duration_{0};
    double frameRate_ = 0.0;
    int rotation_ = 0;

    TimeNs soundPos_ = 0;
    // Where the pipeline was last ASKED to be, until a picture has been placed
    // for it, and the pts of the last picture that was. Both exist for one
    // question — what does `currentPts` answer while a seek is in flight and
    // there is no picture — and neither is a second clock: as soon as `cur_`
    // is valid it is the answer and these are not consulted. Answering 0 there
    // is what a scrubbed playhead snapping back to the top of the file looked
    // like.
    TimeNs pendingTarget_ = -1;
    TimeNs lastPts_ = -1;
    // A seek is posted and its picture has not been placed. Set and cleared by
    // the caller's side; `landingNear_` says it was a `seekNear`.
    std::atomic<bool> landing_{false};
    bool landingNear_ = false;
    bool landingIsHere() const;
    // How long a picture lasts, measured, for the files that do not say — the
    // smallest positive gap between two pictures this pipeline has staged. See
    // `frameIntervalNs`, which is the only reader.
    TimeNs seenIntervalNs_ = -1;
    // The moment last advanced to, and since when (host time) it has been that
    // one: whether a clock slaved to the sound has stopped with it. See advanceTo.
    TimeNs advancedTo_ = -1;
    std::chrono::steady_clock::time_point advancedToSince_{};
    // Whether an advance may hand over everything left staged once the source
    // is over — see advanceTo. Off only for the duration of a frame step.
    bool presentTail_ = true;

    // Caller-thread state (guarded by callerMu_ to serialize main-thread
    // seek/pumpEvents against raster-thread draw(); never locked by workerThread_).
    mutable std::recursive_mutex callerMu_;
    Picture cur_;
    std::deque<Picture> staged_;
    std::shared_ptr<const std::vector<uint8_t>> shown_;   // currentI420(); of shownDevice_, once asked for
    std::shared_ptr<const util::DevicePicture> shownDevice_;
    util::YuvColour shownColour_;
    std::vector<uint8_t> rgba_;                           // currentRgba(), of rgbaOf_
    std::shared_ptr<const std::vector<uint8_t>> rgbaOf_;
    int frameW_ = 0;
    int frameH_ = 0;
    Counts counts_;
    TimeNs shownTook_ = -1;

    // Worker thread & sync
    std::thread workerThread_;
    mutable std::mutex mutex_;
    std::condition_variable cvWorker_;
    std::condition_variable cvCaller_;
    std::atomic<bool> workerRunning_{false};
    std::atomic<bool> stopWorker_{false};
    std::atomic<int64_t> pendingSeekPts_{-1};
    // The pending seek is a `seekNear`: the first picture after the source's
    // keyframe seek is the landing, and nothing before the target is pruned.
    std::atomic<bool> pendingSeekNear_{false};
    uint64_t pendingSeekEpoch_ = 0;   // the stretch it begins; under mutex_
    std::atomic<bool> workerSeeking_{false};
    std::atomic<bool> flushRequested_{false};
    std::atomic<bool> workerIdle_{false};
    // How far the worker may decode, in the stream's own timestamps. Written by
    // the caller whenever it says which moment it is showing (advanceTo), asks
    // to be shown one (drainThrough) or moves (seekTo); read by the worker
    // before it pulls another packet.
    //
    // A worker with no ceiling decodes until the ring is full, which is not the
    // pipeline the rest of the system was built against: the *synchronous*
    // pipeline decoded "until something is staged", one picture of lead, and a
    // producer on the other end of a live source reads that ask as the moment
    // the screen has reached. ffmpeg-bro's output preview is exactly that — it
    // makes the next picture one frame after the last one asked for — so a
    // reader running a second ahead asked it for pictures past the moment its
    // own sound had reached, it stopped making them, and the element's decoder
    // ended its video track on the read timeout. A preview that played its
    // sound perfectly over one frozen frame.
    //
    // It is also the memory: 32 pictures of 4K YUV is 400 MB per element, on a
    // timeline that holds one element per clip near the playhead.
    std::atomic<int64_t> decodeCeiling_{0};
    // The newest picture the worker has produced for the position the pipeline
    // is at now, or -1 for "nothing since the last seek". The atomic twin of
    // `workerNewestPts_`, published for `decodedThrough` — which is asked from
    // the main thread, where none of the caller-thread picture state may be
    // read. Cleared by the caller in `seekTo` before the request is posted, and
    // by the worker as it takes one up: the pictures on either side of a seek
    // belong to different positions, so one must never answer for the other.
    std::atomic<int64_t> decodedThroughNs_{-1};
    // **Which stretch of playing the pictures in the ring belong to.**
    //
    // A number that only grows: a seek raises it by two, going round to the
    // start by one. The worker is in the caller's stretch or, looping, in the
    // round after it (`epoch_ + 1`), never further, so a seek's number is one
    // that nothing has been stamped with. A picture of the next round stays in
    // the ring, behind all of this one's, until `loopBack`; one of a stretch
    // that has been left is recycled as it comes out.
    //
    // Why pictures are stamped at all:
    // `decodedQueue_` is a single-producer single-consumer ring and the
    // consumer is this thread. The worker used to empty it itself at the
    // top of `performWorkerSeek`, to be rid of the pictures it had pushed
    // for the position being left — which made two threads pop one SPSC
    // ring. `drainThrough` pops in a tight loop from the instant a seek is
    // posted, which is exactly when the worker takes it up, so the two
    // overlapped on every step: measured at ~35 genuine simultaneous pops
    // per run of tests/video/test_frame_step.js. Both threads read the same
    // `head_`, moved out of the same slot and advanced it twice, so one
    // picture was move-assigned from two threads at once (its `yuv` vector,
    // concurrently) and a second was skipped. That is a torn heap — the run
    // died with STATUS_HEAP_CORRUPTION after the test had passed — and a
    // picture that silently went missing, which is the frame a back step
    // was looking for. Roughly one run in thirty, either way.
    //
    // So the worker no longer pops: it stamps, and the ring keeps one
    // consumer, and no lock joins the per-frame path.
    //
    // Written by the caller.
    std::atomic<uint64_t> epoch_{0};
    // Every stretch before this number has been made to its end: the worker has
    // read the file out and pushed the last picture. Written by the worker (by
    // the caller for a file with no picture, which has none).
    std::atomic<uint64_t> epochsOver_{0};
    std::atomic<bool> looping_{false};
    // The stretch whose seek ended for want of packets, with the target shown by
    // what had come: a page's stream ends there for now. All that there is has
    // been pushed, and shows until `soughtTo_`. Written by the worker.
    std::atomic<uint64_t> soughtEpoch_{UINT64_MAX};
    std::atomic<int64_t> soughtTo_{-1};
    bool soughtIsHere() const;

    // Worker thread internal state
    TimeNs workerReadTo_ = -1;   // where the packets read since the last seek end
    std::vector<Picture> workerPool_;
    std::deque<Picture> workerStaged_;
    // Set for the duration of performWorkerSeek. While it is set, decoded
    // pictures go to `workerStaged_` rather than straight into the ring, which
    // is what lets the seek prune the frames before its target and notice when
    // it has decoded past it — both of which were written and neither of which
    // ran, because collectFramesWorker pushed into the ring and the seek's loop
    // only ever saw the overflow.
    bool workerInSeek_ = false;
    // The stretch the worker is making pictures for. Worker-thread only.
    uint64_t workerEpoch_ = 0;
    // The newest picture the worker has produced, so it can tell whether it is
    // already past `decodeCeiling_`. Worker-thread only.
    TimeNs workerNewestPts_ = -1;
    bool drained_ = false;
    // When each packet still in the decoder went in, by its time; and what the
    // decoder has cost since it last gave a picture (video/decode_limits.h).
    std::deque<std::pair<TimeNs, std::chrono::steady_clock::time_point>> submitted_;
    int64_t decodeNs_ = 0;
    Codec codec_ = Codec::Unknown;

    // Bounded queues between worker and caller
    SpscRing<Picture> decodedQueue_{32};
    SpscRing<Picture> recycleQueue_{32};
};

} // namespace bro::video
