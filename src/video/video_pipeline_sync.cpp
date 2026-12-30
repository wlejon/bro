#include "video/video_pipeline.h"

#include "util/yuv_to_rgb.h"

#include <chrono>

namespace bro::video {

// How long any of the three blocking calls here — `flush`, and the two waits a
// deliberate single step makes — will wait for the worker before giving up and
// answering with what it has. Nothing on the drawing path waits at all; this is
// the ceiling on a headless frame and on a keypress, not on a drag.
static constexpr auto kWaitCeiling = std::chrono::seconds(5);

// What one headless frame's `flush` will spend waiting for the worker. A frame
// decode is single-digit milliseconds, so this is two orders of magnitude of
// slack — and it is bounded at all because the alternative is a source that has
// stopped producing (a finished render, a camera unplugged) freezing the pump
// for `kWaitCeiling` on every frame.
static constexpr auto kFrameWait = std::chrono::milliseconds(100);

// A playing clock slaved to the sound that has read the same for this long has
// stopped: the device takes samples in blocks of ten milliseconds or so.
static constexpr auto kClockStopped = std::chrono::milliseconds(60);

// How many pictures the worker may run ahead of the moment being shown, and
// what that is in time when the file will not say its frame rate.
//
// Six, and the number is a compromise between two failures that have both been
// measured. The synchronous pipeline this replaced kept ONE — it decoded until
// a picture was staged and stopped — which is what makes a live producer's
// "the screen has reached this moment" reading true, and one is too few to
// absorb a decode that takes longer than a frame, which is the stutter the
// worker exists to remove. Thirty-two — the ring, which was the only bound
// there was — is a second of lead at 25 fps, far enough ahead that ffmpeg-bro's
// output preview stopped making pictures at all.
static constexpr int kLeadFrames = 6;
static constexpr TimeNs kLeadNsUnknownRate = 250 * 1000000LL;

TimeNs VideoPipeline::currentPts() const {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!vdec_) return soundPos_;
    // No picture: a seek is in flight, or the worker has not handed one over
    // yet. The honest answer is where the pipeline was asked to be, and the
    // position it last showed if it was never asked for anything — 0 is a
    // claim about the file and the two below are claims about this pipeline.
    if (!cur_.valid) {
        const int64_t pending = pendingSeekPts_.load(std::memory_order_relaxed);
        if (pending >= 0) return static_cast<TimeNs>(pending);
        if (pendingTarget_ >= 0) return pendingTarget_;
        return lastPts_ >= 0 ? lastPts_ : 0;
    }
    // The pictures answer for as long as there are any. Once they have run out
    // the clock takes over — see the header for why that is not a second clock
    // arbitrating — and it is clamped to the length so a position can never be
    // reported past the end of the resource it belongs to.
    if (!clock_ || !clock_->isPlaying() || !isEnded()) return cur_.pts;
    const TimeNs now = clock_->nowNs();
    if (now <= cur_.pts) return cur_.pts;
    const TimeNs length = duration_;
    return length > 0 && now > length ? length : now;
}

TimeNs VideoPipeline::shownPts() const {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    return cur_.valid ? cur_.pts : currentPts();
}

bool VideoPipeline::clockStopped() const {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    return clock_ && !clock_->runsPastEnd() && clock_->isPlaying() && clock_->nowNs() == advancedTo_ &&
           std::chrono::steady_clock::now() - advancedToSince_ > kClockStopped;
}

bool VideoPipeline::decodedThrough(TimeNs pts) const {
    if (!vdec_) return true;      // no picture to wait for; see the header
    if (pendingSeekPts_.load(std::memory_order_relaxed) >= 0) return false;
    if (workerSeeking_.load(std::memory_order_relaxed)) return false;
    const int64_t made = decodedThroughNs_.load(std::memory_order_relaxed);
    if (made < 0) return false;
    // Nothing more is coming, so what has been made is the whole answer: a wait
    // for a picture past the end of the file would never end.
    if (isOver()) return true;
    if (made >= pts) return true;
    // Or for now, and the last of them shows that moment.
    return soughtEpoch_.load(std::memory_order_acquire) == epoch_.load(std::memory_order_relaxed) &&
           pts < soughtTo_.load(std::memory_order_relaxed);
}

/// A seek has ended at the last picture there is for now, and this thread has
/// taken them all. Asked by the ring's consumer.
bool VideoPipeline::soughtIsHere() const {
    return soughtEpoch_.load(std::memory_order_acquire) == epoch_.load(std::memory_order_relaxed) &&
           !decodedQueue_.peek() && !staged_.empty();
}

/// The worker has made the last picture of the stretch being shown.
bool VideoPipeline::isOver() const {
    return epochsOver_.load(std::memory_order_acquire) > epoch_.load(std::memory_order_relaxed);
}

/// And this thread has taken it: what the ring still holds, if anything, is the
/// next round. Asked by the ring's consumer, as `popCurrent` is.
bool VideoPipeline::allHandedOver() const {
    if (!isOver()) return false;
    const Picture* next = decodedQueue_.peek();
    return !next || next->epoch > epoch_.load(std::memory_order_relaxed);
}

bool VideoPipeline::isEnded() const {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    return !landing_ && pendingSeekPts_.load(std::memory_order_relaxed) < 0 &&
           !workerSeeking_.load(std::memory_order_acquire) &&
           allHandedOver() && staged_.empty();
}

void VideoPipeline::play() { std::lock_guard<std::recursive_mutex> lk(callerMu_); if (clock_) clock_->setPlaying(true); }
void VideoPipeline::pause() { std::lock_guard<std::recursive_mutex> lk(callerMu_); if (clock_) clock_->setPlaying(false); }
bool VideoPipeline::isPlaying() const { std::lock_guard<std::recursive_mutex> lk(callerMu_); return clock_ && clock_->isPlaying(); }

void VideoPipeline::setRate(double rate) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (clock_) clock_->setRate(rate);
}

void VideoPipeline::setClock(std::unique_ptr<MediaClock> clock) {
    if (!clock) return;
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (clock_) {
        const bool playing = clock_->isPlaying();
        const double rate = clock_->rate();
        const TimeNs pos = clock_->nowNs();
        clock->setRate(rate);
        clock->seekTo(pos);
        clock->setPlaying(playing);
    }
    clock_ = std::move(clock);
}

void VideoPipeline::seekTo(TimeNs pts) { postSeek(pts, false); }

void VideoPipeline::postSeek(TimeNs pts, bool near) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!source_) return;
    pendingTarget_ = pts;
    // Stored rather than raised: a seek is a new position and a backward one
    // must not leave the worker licensed to decode where the playhead was.
    decodeCeiling_.store(static_cast<int64_t>(pts) + leadNs(), std::memory_order_relaxed);
    if (!vdec_) {
        if (clock_) clock_->seekTo(pts);
        advanceTo(pts);
        return;
    }
    landing_ = true;
    landingNear_ = near;

    while (!staged_.empty()) {
        recycleCaller(std::move(staged_.front()));
        staged_.pop_front();
    }
    recycleCaller(std::move(cur_));

    Picture oldFrame;
    while (decodedQueue_.tryPop(oldFrame)) {
        recycleCaller(std::move(oldFrame));
    }

    // Before the request is posted, so that nothing can read "a picture for that
    // moment has been made" between the two and get the answer for the position
    // being left — see `decodedThroughNs_`. The worker clears it again as it
    // takes the seek up.
    decodedThroughNs_.store(-1, std::memory_order_relaxed);

    // A new stretch, which the worker is told of with the request. Anything
    // still stamped with a number below it was made for the position being left
    // and is dropped on the way out of the ring — see `popCurrent`.
    //
    // It is not over from this line on, whatever the worker says of the one it
    // is in: a seek is a promise that more pictures are coming, and `isEnded()`
    // is read on THIS thread on the line after the ask. An element that still
    // said `ended` there would not play again.
    const uint64_t epoch = epoch_.load(std::memory_order_relaxed) + 2;
    epoch_.store(epoch, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        pendingSeekNear_ = near;
        pendingSeekEpoch_ = epoch;
        pendingSeekPts_ = pts;
    }
    cvWorker_.notify_one();
    if (clock_) clock_->seekTo(pts);
}

void VideoPipeline::setLooping(bool on) {
    if (looping_.exchange(on, std::memory_order_relaxed) != on) cvWorker_.notify_one();
}

bool VideoPipeline::loopBack(bool carry) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!vdec_ || !workerRunning_ || duration_ <= 0 || !looping_ || !isEnded()) return false;
    const uint64_t next = epoch_.load(std::memory_order_relaxed) + 1;
    const auto deadline = std::chrono::steady_clock::now() + kFrameWait;
    while (!decodedQueue_.peek()) {
        // A round with no picture in it, or a worker that is not coming.
        if (epochsOver_.load(std::memory_order_acquire) > next && !decodedQueue_.peek()) return false;
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::unique_lock<std::mutex> lock(mutex_);
        cvWorker_.notify_one();
        cvCaller_.wait_for(lock, std::chrono::milliseconds(1));
    }

    // What the clock has run past the end is time already played of the next
    // round: dropped, every round would be that much late (including on a slow
    // machine drawing 10-15 fps, where one frame exceeds 50 ms). Past a quarter
    // second (or half a short clip) is a page that stood still, so it goes on
    // from the start.
    const TimeNs now = clock_ ? clock_->nowNs() : 0;
    const TimeNs maxCarry = std::min(duration_ / 2, static_cast<TimeNs>(250 * 1000000LL));
    const TimeNs past = carry && now > duration_ && now - duration_ < maxCarry ? now - duration_ : 0;
    // The ceiling before the number: the worker takes its pictures for as far on
    // as a round until it sees the number change.
    decodeCeiling_.store(static_cast<int64_t>(past) + leadNs(), std::memory_order_relaxed);
    epoch_.store(next, std::memory_order_release);
    if (clock_) clock_->seekTo(past);
    recycleCaller(std::move(cur_));
    pendingTarget_ = past;
    advanceTo(past);
    return true;
}

void VideoPipeline::seekNear(TimeNs pts) { postSeek(pts, true); }

/// The picture a seek is waiting for is staged, or no more are coming.
bool VideoPipeline::landingIsHere() const {
    if (pendingSeekPts_.load(std::memory_order_relaxed) >= 0) return false;
    // A near one's is the first there is, the keyframe the source went to.
    if (landingNear_ && !staged_.empty()) return true;
    // (The worker makes a few more after it before its seek is over, and waits
    // for them where a page's stream ends for now.)
    if (!staged_.empty() && staged_.back().pts >= pendingTarget_) return true;
    if (workerSeeking_.load(std::memory_order_acquire)) return false;
    return allHandedOver() || soughtIsHere();
}

/// Let the worker decode `kLeadFrames` past `from`. Raised and never lowered:
/// a draw says which moment the screen has reached, a wait says which moment it
/// needs, and whichever is further on is what may be decoded. A seek is the one
/// thing that puts it back — it is a new position, not a later one — and does
/// so by storing rather than through here.
void VideoPipeline::allowDecodeThrough(TimeNs from) {
    const int64_t want = static_cast<int64_t>(from) + leadNs();
    int64_t seen = decodeCeiling_.load(std::memory_order_relaxed);
    while (want > seen &&
           !decodeCeiling_.compare_exchange_weak(seen, want, std::memory_order_relaxed)) {
    }
}

TimeNs VideoPipeline::leadNs() const {
    return frameRate_ > 0.0 ? static_cast<TimeNs>(kLeadFrames * 1e9 / frameRate_)
                            : kLeadNsUnknownRate;
}

/// How long one picture lasts here, declared or measured.
///
/// **A container need not say, and the end of the file is where that shows.**
/// The last picture of a file starts one interval before its duration, so a wait
/// that has to know whether it is being asked for the final frame has to know
/// how long a frame is — and with `frameRate_` at zero the answer was "no
/// interval at all", which put the last picture strictly inside the file and
/// turned `drainThrough`'s end-of-file wait off. What that looked like: a settle
/// on the last frame returned the moment that picture arrived, so `isEnded()` on
/// the line after it was true or false depending on whether the worker had got
/// round to the two reads that discover the EOF. One test in three.
///
/// So it is measured when it is not declared: the smallest positive gap between
/// two pictures this pipeline has actually handed to the screen, which is the
/// frame interval by construction — pictures are staged and presented in
/// presentation order, and a gap larger than one frame is a picture that was
/// skipped or a seek. Nothing is inferred from one picture, so a file settled at
/// its own end before anything else has been shown falls back to the same zero
/// as before and is no worse.
///
/// Deliberately not `leadNs`'s fallback, which is a *policy* — how far ahead of
/// the screen the worker may run — rather than a measurement, and is answered
/// for a pipeline that has decoded nothing at all.
TimeNs VideoPipeline::frameIntervalNs() const {
    if (frameRate_ > 0.0) return static_cast<TimeNs>(1e9 / frameRate_);
    return seenIntervalNs_ > 0 ? seenIntervalNs_ : 0;
}

/// Put a picture the worker has handed over on the caller's staging deque.
///
/// One place rather than two `push_back`s, because the gap between the picture
/// going on and the one before it is the only measurement of the frame interval
/// there is — see `frameIntervalNs`. The picture before it is the back of the
/// deque, or the one on the screen when the deque is empty.
void VideoPipeline::stage(Picture&& p) {
    const TimeNs prev = !staged_.empty() ? staged_.back().pts
                                         : (cur_.valid ? cur_.pts : -1);
    if (prev >= 0 && p.pts > prev) {
        const TimeNs gap = p.pts - prev;
        if (seenIntervalNs_ < 0 || gap < seenIntervalNs_) seenIntervalNs_ = gap;
    }
    staged_.push_back(std::move(p));
}

/// Wait until the worker has handed over a picture at or past `pts`, staging
/// everything it produces on the way. A negative `pts` asks only for the first
/// picture there is, which is what an `open` wants.
///
/// This is the one thing the async pipeline needed and did not have. The ring
/// between the two threads holds 32 pictures, so *where a seek lands* was a
/// function of how far the worker happened to have got: a keyframe a second
/// behind the target fills the ring with frames that never reach it, the
/// caller adopts the last one it can see, and the same seek on the same file
/// answers with a different frame on the next run. Every "the same picture"
/// comparison in ffmpeg-bro's suites is that determinism, measured in dB.
void VideoPipeline::drainThrough(TimeNs pts, std::chrono::milliseconds budget) {
    if (!vdec_ || !workerRunning_) return;

    // **Never wait for a picture the stream cannot contain.** A media element's
    // clock goes on running past the last frame — that is how `currentPts`
    // reports the end of a file at all — so a wait that chased it asked for a
    // picture at 11.6 s of a ten-second render and sat there until it gave up.
    // One of those is five seconds on the thread pumping a headless frame, and
    // it is exactly the frame a finished preview is on.
    //
    // Asking AT that last instant rather than past it is a different question
    // and `atEnd` is what carries it: "the last picture, and is there anything
    // after it?" A wait that stopped at the picture answered the first half
    // only, so `isEnded()` on the next line was still false — not because the
    // file goes on but because the worker had not yet been asked to find out.
    // Waiting for the EOF it is about to reach anyway is what makes settling at
    // the end of a file mean the end of the file.
    bool atEnd = false;
    if (duration_ > 0) {
        // `frameIntervalNs`, not `frameRate_` alone: a container that declares
        // no rate is exactly the case where this went wrong.
        const TimeNs frame = frameIntervalNs();
        const TimeNs last = duration_ > frame ? duration_ - frame : 0;
        if (pts >= last) {
            pts = last;
            atEnd = true;
        }
    }

    const auto deadline = std::chrono::steady_clock::now() + budget;
    if (pts >= 0) allowDecodeThrough(pts);

    while (true) {
        Picture incoming;
        while (popCurrent(incoming)) stage(std::move(incoming));
        cvWorker_.notify_one();

        // Where a page's stream ends for now, there is no more to wait for.
        if (landing_ && !landingNear_ && pts <= pendingTarget_ && landingIsHere() && (!atEnd || soughtIsHere())) return;
        const bool seeking = pendingSeekPts_.load(std::memory_order_relaxed) >= 0 ||
                             workerSeeking_.load(std::memory_order_relaxed);
        if (!seeking) {
            const bool have =
                pts < 0 ? (cur_.valid || !staged_.empty())
                        : (!staged_.empty() ? staged_.back().pts >= pts
                                            : cur_.valid && cur_.pts >= pts);
            // Nothing more is coming: the answer is what has arrived. Checked
            // before `have` so that a wait at the end of the file ends on the
            // EOF rather than on the deadline.
            if (allHandedOver()) return;
            if (have && !atEnd) return;
        }
        if (std::chrono::steady_clock::now() > deadline) return;

        std::unique_lock<std::mutex> lock(mutex_);
        flushRequested_ = true;
        cvWorker_.notify_one();
        cvCaller_.wait_for(lock, std::chrono::milliseconds(2));
    }
}

void VideoPipeline::flush(TimeNs through) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!vdec_ || !workerRunning_) return;

    // Through whichever is further on: the instant the caller named, the seek
    // that has been asked for and not yet answered, and the position the clock
    // has reached. The clock is the half that matters headless — a run there
    // fast-forwards time in steps a real decode would take much longer than, so
    // waiting only for a seek left a playing element showing the frame it had
    // when the step began.
    // A seek is waited for, however long it takes, and lands with the advance
    // after this: how far the clock has run on meanwhile is not its business.
    if (landing_) {
        drainThrough(landingNear_ ? -1 : pendingTarget_, kWaitCeiling);
        return;
    }
    TimeNs want = through;
    if (pendingTarget_ > want) want = pendingTarget_;
    if (clock_) {
        const TimeNs now = clock_->nowNs();
        if (now > want) want = now;
    }
    // A frame's worth of patience and no more. This is called once per headless
    // frame, so what it may cost is the price of a late picture — a deliberate
    // step or a caller that named an instant (`settleAt`) is what may wait for
    // seconds, and both of those are somebody asking rather than a clock ticking.
    drainThrough(want, kFrameWait);

    if (!cur_.valid && !staged_.empty()) {
        recycleCaller(std::move(cur_));
        cur_ = std::move(staged_.front());
        staged_.pop_front();
        pendingTarget_ = -1;
        show();
    }
}

/// A step is the one place a caller is allowed to wait for the worker, and it
/// has to be: the header's contract is that a step lands on a real decoded
/// picture and that the walk is exactly reversible, which cannot be answered
/// with "whatever has arrived". A deliberate keypress may take a few
/// milliseconds; a drag may not, and a drag goes through `seekTo`, which never
/// waits for anything.
bool VideoPipeline::stepFrame(int direction) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!source_ || !vdec_) return false;

    if (direction < 0) {
        if (!cur_.valid || cur_.pts <= 0) return false;
        const TimeNs was = cur_.pts;

        // Restart the demuxer a little BEFORE the picture on screen, then
        // decode forward and keep the last frame that is still earlier than
        // it. Comparing frames is exact — their timestamps are already in ns —
        // so the only question is where to restart from.
        //
        // Not one nanosecond before: a demuxer converts the target into the
        // container's own timebase, where one nanosecond is far below a tick,
        // and the rounding puts it back on the current frame. When that frame
        // is a keyframe the seek then lands on the frame we are trying to
        // leave, the step reports nothing to do, and stepping back stalls
        // there for good — which is exactly what a viewer sees as "it won't
        // go back past this point".
        //
        // A wider guard is never wrong, only slower: from wherever we land we
        // still decode forward to the frame just before `was`. So start at a
        // couple of frames and widen hard if the file disagrees.
        TimeNs guard = frameRate_ > 0.0
                           ? static_cast<TimeNs>(2e9 / frameRate_)
                           : 100 * 1000000LL;                     // 100 ms
        for (int attempt = 0; attempt < 6; ++attempt) {
            const TimeNs target = was > guard ? was - guard : 0;
            seekTo(target);
            landing_ = false;   // the search below says where it lands
            // Through `was` and not merely "until something arrived": stopping
            // at the first candidate answers with whatever the worker had got
            // to, so a back step jumped several frames and sixty forward
            // followed by sixty back no longer came home.
            drainThrough(was, kWaitCeiling);
            // Everything the search does not want stays staged, which is what
            // makes the step after this one free — and, going the other way,
            // exactly reversible: the picture a forward step wants is the one
            // this call left at the front of the queue.
            presentNext(was - 1);

            if (cur_.valid && cur_.pts < was) {
                if (clock_) clock_->seekTo(cur_.pts);
                return true;
            }
            if (target == 0) break;
            guard *= 8;
        }
        return false;
    }

    if (direction == 0) return false;

    // Forward: whatever picture comes after the one on screen.
    const TimeNs current = cur_.valid ? cur_.pts : -1;
    drainThrough(current + 1, kWaitCeiling);
    while (!staged_.empty() && staged_.front().pts <= current) {
        recycleCaller(std::move(staged_.front()));
        staged_.pop_front();
    }
    if (staged_.empty()) return false;

    const TimeNs t = staged_.front().pts;
    if (clock_) clock_->seekTo(t);
    presentNext(t);
    return true;
}

/// Pop the next picture that belongs to where the pipeline is now.
///
/// The caller thread is the ring's only consumer, and this is the only way
/// a picture leaves it to be *shown* — `seekTo` and the reset in
/// `adoptSource` empty it wholesale, which is a different question. A
/// picture stamped with an older epoch was made for a position that has
/// since been left: it is recycled rather than staged, and rather than
/// emptied out from under this thread by the worker, which is what used to
/// happen. One stamped with the next is the round to come, and stays where it
/// is. See `epoch_`.
bool VideoPipeline::popCurrent(Picture& out) {
    const uint64_t want = epoch_.load(std::memory_order_relaxed);
    for (const Picture* head; (head = decodedQueue_.peek()) && head->epoch <= want;) {
        decodedQueue_.tryPop(out);
        if (out.epoch == want) return true;
        // Never shown, so it is not where the pipeline last was either:
        // `recycleCaller` reads `valid` to answer that.
        out.valid = false;
        recycleCaller(std::move(out));
    }
    return false;
}

void VideoPipeline::recycleCaller(Picture&& p) {
    if (p.valid) lastPts_ = p.pts;
    p.valid = false;
    p.pts = -1;
    p.device.reset();
    if (p.w > 0 && p.h > 0) {
        recycleQueue_.tryPush(std::move(p));
    }
    p = Picture{};
}

void VideoPipeline::show() {
    if (!cur_.valid || cur_.w <= 0 || cur_.h <= 0) return;
    ++counts_.shown;
    shownTook_ = cur_.took;
    if (cur_.device) {
        frameW_ = cur_.w;
        frameH_ = cur_.h;
        shownColour_ = cur_.colour;
        shownDevice_ = std::move(cur_.device);
        shown_.reset();
        return;
    }
    const size_t cSize = static_cast<size_t>((cur_.w + 1) / 2) * ((cur_.h + 1) / 2);
    if (cur_.yuv.size() < (static_cast<size_t>(cur_.w) * cur_.h + cSize * 2) * cur_.colour.bytes()) return;
    frameW_ = cur_.w;
    frameH_ = cur_.h;
    shownColour_ = cur_.colour;
    // Moved, not copied: whoever draws the picture shares these very planes.
    shown_ = std::make_shared<const std::vector<uint8_t>>(std::move(cur_.yuv));
    shownDevice_.reset();
    cur_.yuv = {};
}

const std::shared_ptr<const std::vector<uint8_t>>& VideoPipeline::currentI420() {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!shown_ && shownDevice_) {
        std::vector<uint8_t> planes = shownDevice_->read();
        if (!planes.empty()) shown_ = std::make_shared<const std::vector<uint8_t>>(std::move(planes));
    }
    return shown_;
}

const std::vector<uint8_t>& VideoPipeline::currentRgba() {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (rgbaOf_ == currentI420()) return rgba_;
    rgbaOf_ = shown_;
    if (!shown_) { rgba_.clear(); return rgba_; }
    const int b = shownColour_.bytes(), wide = frameW_ * b, cw = (frameW_ + 1) / 2 * b;
    const size_t ySize = static_cast<size_t>(wide) * frameH_;
    const size_t cSize = static_cast<size_t>(cw) * ((frameH_ + 1) / 2);
    rgba_.resize(static_cast<size_t>(frameW_) * frameH_ * 4);
    const uint8_t* y = shown_->data();
    util::i420ToRgba(y, y + ySize, y + ySize + cSize, wide, cw, cw, frameW_, frameH_,
                     rgba_.data(), frameW_ * 4, shownColour_);
    return rgba_;
}

/// `advanceTo` with the end-of-stream tail rule off: exactly the pictures whose
/// moment has come and no more. A step moves by one picture whether or not the
/// file has ended, which is the difference between walking to the last frame and
/// jumping to it.
bool VideoPipeline::presentNext(TimeNs at) {
    presentTail_ = false;
    const bool changed = advanceTo(at);
    presentTail_ = true;
    return changed;
}

bool VideoPipeline::settleAt(TimeNs nowNs) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    // `kWaitCeiling` and not the frame budget: this is somebody naming an
    // instant and saying they want the picture at it, which is a question that
    // may cost a whole GOP to answer and is worth what it costs.
    drainThrough(nowNs, kWaitCeiling);
    // `presentNext` — the landing rule with the end-of-stream tail rule off.
    // The tail is a playing clock's business: once the pictures have run out,
    // what is still staged is due, or the last frame of a file is never shown.
    // Somebody who NAMES an instant is asking a different question, and the tail
    // answers it with the end of the file. A short clip decodes to EOS in the
    // time the ask takes, so a seek to 0.3 s of a 0.6 s file landed on 0.5 —
    // not a frame late, the whole rest of the clip late, and only on a machine
    // slow enough for the worker to have finished first.
    return presentNext(nowNs);
}

bool VideoPipeline::advance() {
    if (!clock_) return false;
    return advanceTo(clock_->nowNs());
}

bool VideoPipeline::advanceTo(TimeNs nowNs) {
    std::lock_guard<std::recursive_mutex> lk(callerMu_);
    if (!source_) return false;
    if (!vdec_) {
        soundPos_ = nowNs < 0 ? 0 : nowNs;
        if (duration_ > 0 && soundPos_ >= duration_) {
            soundPos_ = duration_;
            epochsOver_ = epoch_ + 1;
        } else {
            epochsOver_ = epoch_.load();
        }
        return false;
    }

    // Which moment the screen has reached, which is the whole of what licenses
    // the worker to decode any further. See `decodeCeiling_`.
    allowDecodeThrough(nowNs);

    Picture incoming;
    while (popCurrent(incoming)) {
        stage(std::move(incoming));
    }
    cvWorker_.notify_one();

    // A seek shows its own picture and none on the way to it, at the instant it
    // was sent to however long it took: a clock that runs by itself goes on from
    // there. One slaved to the sound has stood, as the sound was held.
    const bool sought = landing_;
    if (sought) {
        if (!landingIsHere()) return false;
        landing_ = false;
        if (landingNear_ && !staged_.empty()) {
            pendingTarget_ = std::min(pendingTarget_, staged_.front().pts);
            decodeCeiling_.store(static_cast<int64_t>(pendingTarget_) + leadNs(), std::memory_order_relaxed);
        }
        if (clock_ && (landingNear_ || clock_->runsPastEnd())) clock_->seekTo(pendingTarget_);
        nowNs = pendingTarget_;
    }

    bool changed = false;

    // **Once the source is over, what is left staged is due** as soon as the clock
    // has stopped. Not before: the worker is some pictures ahead when it finds the
    // end, and showing them all at once skips to the last one and stands there.
    // But waiting for the clock to reach them assumes one that goes on moving,
    // and an audio-slaved one stops when the sound does — the sound of a file
    // stops with the file, so the last picture and the clock ended up each
    // waiting for the other and the element never reported `ended`. Measured
    // on a 1.5 s render: the picture stopped at 1.40 s with 1.48 s decoded and
    // staged, and playback never finished. `tail` is deliberately not what a
    // frame step uses (see `presentNext`): stepping is one picture at a time
    // whether or not the file has ended.
    const auto host = std::chrono::steady_clock::now();
    if (nowNs != advancedTo_) {
        advancedTo_ = nowNs;
        advancedToSince_ = host;
    }
    const bool tail = presentTail_ && clockStopped() && allHandedOver();

    // Otherwise one rule, and it is the seek contract as well: the picture shown
    // at an instant is the last one at or before it. A seek is `seekTo(t)`
    // followed by an advance to the same `t`, so there is nothing here that
    // knows a seek happened — a second branch for one landed on the first frame
    // at or AFTER the target instead, which is a whole frame late everywhere a
    // suite compares two pictures.
    while (!staged_.empty() && (tail || staged_.front().pts <= nowNs)) {
        recycleCaller(std::move(cur_));
        cur_ = std::move(staged_.front());
        staged_.pop_front();
        // The one before it was never shown.
        if (changed && !sought && !tail && isPlaying()) ++counts_.dropped;
        changed = true;
    }

    if (!cur_.valid && !staged_.empty()) {
        recycleCaller(std::move(cur_));
        cur_ = std::move(staged_.front());
        staged_.pop_front();
        changed = true;
    }

    if (changed) {
        pendingTarget_ = -1;   // a picture has been placed; `cur_` is the answer
        show();
    }
    return changed;
}

} // namespace bro::video
