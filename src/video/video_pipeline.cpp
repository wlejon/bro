#include "video/video_pipeline.h"

#include "video/decode_limits.h"
#include "video/media_backend.h"

#include "util/log.h"

#include <chrono>
#include <cstring>

namespace bro::video {

VideoPipeline::VideoPipeline() {
    clock_ = std::make_unique<FileClock>();
}

VideoPipeline::~VideoPipeline() {
    stopWorker();
}

void VideoPipeline::startWorker() {
    if (workerRunning_) return;
    stopWorker_ = false;
    workerRunning_ = true;
    workerThread_ = std::thread([this] { workerLoop(); });
}

void VideoPipeline::stopWorker() {
    if (!workerRunning_) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopWorker_ = true;
    }
    cvWorker_.notify_all();
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    workerRunning_ = false;
}

bool VideoPipeline::adoptSource(const MediaBackend& backend,
                                std::unique_ptr<MediaSource> source) {
    stopWorker();
    std::lock_guard<std::recursive_mutex> lk(callerMu_);

    videoTrackId_ = 0;
    audioTrackId_ = 0;
    audioRate_ = 0;
    audioChannels_ = 0;
    duration_ = 0;
    frameRate_ = 0.0;
    rotation_ = 0;
    frameW_ = 0;
    frameH_ = 0;
    soundPos_ = 0;
    vdec_.reset();
    adec_.reset();
    staged_.clear();
    workerStaged_.clear();
    cur_ = Picture{};
    shown_.reset();
    shownDevice_.reset();

    // Both rings, and the pool. A second `src` on the same element shares
    // nothing with the first: pictures left over are the previous file's,
    // at the previous file's size, and the epoch that would otherwise tell
    // them apart is the very one this file is about to be stamped with —
    // so they would be staged as if they belonged to it. `stopWorker`
    // above has joined, so this is the only thread here.
    Picture stale;
    while (decodedQueue_.tryPop(stale)) {}
    while (recycleQueue_.tryPop(stale)) {}
    workerPool_.clear();
    workerEpoch_ = epoch_.load(std::memory_order_relaxed);
    epochsOver_ = workerEpoch_;
    drained_ = false;
    pendingSeekPts_ = -1;
    pendingTarget_ = -1;
    landing_ = false;
    lastPts_ = -1;
    workerInSeek_ = false;
    workerNewestPts_ = -1;
    decodedThroughNs_ = -1;
    decodeCeiling_ = 0;
    // A different file is a different frame interval, and nothing measured about
    // the last one says anything about this one.
    seenIntervalNs_ = -1;
    counts_ = {};
    shownTook_ = -1;
    submitted_.clear();
    decodeNs_ = 0;
    codec_ = Codec::Unknown;

    TimeNs videoDuration = 0;
    TimeNs audioDuration = 0;

    tracks_ = source->tracks();
    for (const auto& t : tracks_) {
        if (t.kind == TrackKind::Video && videoTrackId_ == 0) {
            if (wantedVideo_ && t.id != wantedVideo_) continue;
            auto dec = backend.makeVideoDecoder ? backend.makeVideoDecoder(t) : nullptr;
            if (!dec) continue;
            vdec_ = std::move(dec);
            vdec_->keepOnDevice(true);
            videoTrackId_ = t.id;
            codec_ = t.codec;
            frameW_ = static_cast<int>(t.width);
            frameH_ = static_cast<int>(t.height);
            videoDuration = t.durationNs;
            frameRate_ = t.frameRate;
            const int r = ((t.rotationDegrees % 360) + 360) % 360;
            rotation_ = (r == 90 || r == 180 || r == 270) ? r : 0;
        } else if (t.kind == TrackKind::Audio && audioTrackId_ == 0) {
            auto dec = backend.makeAudioDecoder ? backend.makeAudioDecoder(t) : nullptr;
            if (!dec) continue;
            adec_ = std::move(dec);
            audioTrackId_ = t.id;
            audioRate_ = t.sampleRate;
            audioChannels_ = t.channels;
            audioDuration = t.durationNs;
        }
    }

    if (!vdec_ && !adec_) return false;

    duration_ = videoDuration > audioDuration ? videoDuration : audioDuration;

    if (!vdec_) {
        source->setActiveTracks({});
        source_ = std::move(source);
        return true;
    }

    source->setActiveTracks({videoTrackId_});
    source_ = std::move(source);

    startWorker();
    flush();

    return true;
}

bool VideoPipeline::open(const std::string& path) {
    for (const auto& backend : mediaBackends()) {
        if (!backend.open) continue;
        auto source = backend.open(path);
        if (!source) continue;
        if (adoptSource(backend, std::move(source))) {
            LOG_INFO("video: '%s' opened by the %s backend", path.c_str(),
                     backend.name.c_str());
            return true;
        }
    }
    return false;
}

VideoPipeline::Picture VideoPipeline::takePictureWorker() {
    Picture p;
    if (recycleQueue_.tryPop(p)) {
        p.valid = false;
        p.pts = -1;
        return p;
    }
    if (!workerPool_.empty()) {
        p = std::move(workerPool_.back());
        workerPool_.pop_back();
        return p;
    }
    return Picture{};
}

void VideoPipeline::recycleWorker(Picture&& p) {
    p.valid = false;
    p.pts = -1;
    p.device.reset();
    if (workerPool_.size() < 32) workerPool_.push_back(std::move(p));
    p = Picture{};
}

void VideoPipeline::storeFrame(Picture& dst, const VideoFrame& frame) {
    const int w = static_cast<int>(frame.width);
    const int h = static_cast<int>(frame.height);
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return;

    dst.device = frame.device;
    if (frame.device) {
        dst.w = w;
        dst.h = h;
        dst.pts = frame.pts;
        dst.colour = frame.colour;
        dst.valid = true;
        return;
    }

    const int b = frame.colour.bytes(), row = w * b, cw = (w + 1) / 2 * b, ch = (h + 1) / 2;   // bytes across
    if (!frame.y || !frame.u || !frame.v ||
        frame.strideY < row || frame.strideU < cw || frame.strideV < cw) {
        return;
    }
    const size_t ySize = static_cast<size_t>(row) * h;
    const size_t cSize = static_cast<size_t>(cw) * ch;
    dst.yuv.resize(ySize + cSize * 2);
    dst.w = w;
    dst.h = h;
    dst.pts = frame.pts;
    dst.colour = frame.colour;
    dst.valid = true;

    uint8_t* dstY = dst.yuv.data();
    uint8_t* dstU = dstY + ySize;
    uint8_t* dstV = dstU + cSize;
    for (int i = 0; i < h; ++i)
        std::memcpy(dstY + static_cast<size_t>(i) * row, frame.y + static_cast<size_t>(i) * frame.strideY, row);
    for (int i = 0; i < ch; ++i) {
        std::memcpy(dstU + static_cast<size_t>(i) * cw, frame.u + static_cast<size_t>(i) * frame.strideU, cw);
        std::memcpy(dstV + static_cast<size_t>(i) * cw, frame.v + static_cast<size_t>(i) * frame.strideV, cw);
    }
}

/// The worker's own way back to the start of the file, once it has read it out
/// and the element loops. No seek: nothing is dropped, and nobody waits.
void VideoPipeline::beginNextRound() {
    ++workerEpoch_;
    source_->seekTo(0);
    vdec_->flush();
    submitted_.clear();
    if (adec_) adec_->flush();
    drained_ = false;
    // `decodedThroughNs_` stands until the first picture of this round is made:
    // until then the round before it is still the answer.
    workerNewestPts_ = -1;
}

void VideoPipeline::performWorkerSeek(TimeNs target, bool near, uint64_t epoch) {
    if (!source_ || !vdec_) return;

    workerSeeking_ = true;
    workerInSeek_ = true;

    // The stamp every picture from here on carries. Adopted before one is
    // made, so nothing this seek produces can be taken for the position
    // being left — and nothing already in the ring can be taken for this
    // one. The ring is deliberately NOT emptied here: it has a single
    // consumer and this is not that thread. See `epoch_`.
    workerEpoch_ = epoch;
    while (!workerStaged_.empty()) {
        recycleWorker(std::move(workerStaged_.front()));
        workerStaged_.pop_front();
    }

    source_->seekTo(target);
    if (vdec_) vdec_->flush();
    submitted_.clear();
    if (adec_) adec_->flush();
    drained_ = false;
    workerNewestPts_ = -1;   // the pictures after this one are a new position
    workerReadTo_ = -1;
    decodedThroughNs_.store(-1, std::memory_order_relaxed);

    const TimeNs targetUpper = target + 100 * 1000000LL;
    // A near seek keeps everything from the keyframe on: its first picture is
    // where it lands.
    const TimeNs pruneBeforePts = near ? 0 : target > 200 * 1000000LL ? target - 200 * 1000000LL : 0;

    // The newest picture of those left behind. It is what the target shows when
    // the next is after it: a screen recording can hold one for many seconds,
    // and a picture track can end before its sound does.
    Picture held;
    bool prune = true;

    bool reachedTarget = false;
    while (!stopWorker_.load(std::memory_order_relaxed)) {
        if (pendingSeekPts_.load(std::memory_order_relaxed) >= 0) {
            workerInSeek_ = false;
            workerSeeking_ = false;
            return;
        }

        while (!workerStaged_.empty()) {
            Picture p = std::move(workerStaged_.front());
            workerStaged_.pop_front();

            if (p.pts >= targetUpper) {
                reachedTarget = true;
            }

            if (prune && p.pts < pruneBeforePts && !reachedTarget) {
                if (held.valid) recycleWorker(std::move(held));
                held = std::move(p);
                continue;
            }
            if (held.valid) {
                Picture before = std::move(held);
                held = Picture{};
                if (p.pts > target) {
                    prune = false;
                    workerStaged_.push_front(std::move(p));
                    p = std::move(before);
                } else {
                    recycleWorker(std::move(before));
                }
            }

            if (!decodedQueue_.tryPush(std::move(p))) {
                workerStaged_.push_front(std::move(p));
                break;
            }
            if (near) reachedTarget = true;
        }

        if (reachedTarget) break;

        if (!workerStaged_.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }

        // Ahead of the read that says there are no more.
        if (drained_ && held.valid) {
            prune = false;
            workerStaged_.push_back(std::move(held));
            held = Picture{};
            continue;
        }

        // No more has come, and what has shows the target.
        if (workerReadTo_ > target && !source_->packetReady()) {
            if (held.valid) {
                prune = false;
                workerStaged_.push_back(std::move(held));
                held = Picture{};
                continue;
            }
            soughtTo_.store(workerReadTo_, std::memory_order_relaxed);
            soughtEpoch_.store(epoch, std::memory_order_release);
            break;
        }

        bool changed = false;
        if (!pumpOneWorker(&changed)) break;
    }

    workerInSeek_ = false;
    workerSeeking_ = false;
    cvCaller_.notify_all();
}

bool VideoPipeline::collectFramesWorker() {
    if (!vdec_) return false;
    VideoFrame frame;
    bool collectedAny = false, inSoftware = true;
    uint64_t pixels = 0;
    const auto began = std::chrono::steady_clock::now();
    while (vdec_->nextFrame(frame)) {
        Picture p = takePictureWorker();
        storeFrame(p, frame);
        p.epoch = workerEpoch_;
        p.took = -1;
        for (auto it = submitted_.begin(); it != submitted_.end(); ++it) {
            if (it->first != frame.pts) continue;
            p.took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - it->second).count();
            submitted_.erase(it);
            break;
        }
        pixels += static_cast<uint64_t>(frame.width) * frame.height;
        if (frame.device) inSoftware = false;
        // During a seek every picture goes through the staging deque, because
        // that is where the seek decides whether it is still behind its target
        // (throw it away) or past it (stop). Pushing into the ring here instead
        // meant a seek only ever examined the pictures the ring had no room
        // for, so it neither pruned nor stopped and simply filled 32 slots
        // from wherever the keyframe was.
        if (p.pts > workerNewestPts_) {
            workerNewestPts_ = p.pts;
            // Published for `decodedThrough`, which is asked from a thread that
            // may read nothing else here.
            decodedThroughNs_.store(p.pts, std::memory_order_relaxed);
        }
        if (workerInSeek_ || !decodedQueue_.tryPush(std::move(p))) {
            workerStaged_.push_back(std::move(p));
        }
        collectedAny = true;
    }
    decodeNs_ += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count();
    if (pixels) {
        if (inSoftware) noteSoftwareDecode(codec_, pixels, decodeNs_);
        decodeNs_ = 0;
    }
    return collectedAny;
}

bool VideoPipeline::pumpOneWorker(bool* changed) {
    if (!source_) return false;
    if (!source_->packetReady()) {   // it is still to come: a seek posted meanwhile is taken up
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return true;
    }
    MediaPacket pkt;
    if (!source_->readPacket(pkt)) {
        if (!drained_) {
            drained_ = true;
            if (vdec_) vdec_->drain();
            if (collectFramesWorker() && changed) *changed = true;
            return true;
        }
        epochsOver_.store(workerEpoch_ + 1, std::memory_order_release);
        return false;
    }
    if (pkt.trackId != videoTrackId_) return true;
    if (!vdec_) return true;
    if (pkt.pts + pkt.duration > workerReadTo_) workerReadTo_ = pkt.pts + pkt.duration;
    const auto began = std::chrono::steady_clock::now();
    if (submitted_.size() >= 64) submitted_.pop_front();   // packets no picture came of
    submitted_.emplace_back(pkt.pts, began);
    const bool decoded = vdec_->decode(pkt);
    decodeNs_ += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count();
    if (decoded && collectFramesWorker() && changed) *changed = true;
    return true;
}

void VideoPipeline::workerLoop() {
    while (!stopWorker_.load(std::memory_order_relaxed)) {
        if (flushRequested_.exchange(false, std::memory_order_relaxed)) {
            cvCaller_.notify_all();
        }

        // The target and whether it is a near seek are posted together under
        // the lock, so they are taken together under it. Only raise
        // workerSeeking_ when a seek is actually pending so normal playback
        // never spuriously reports seeking.
        bool seekNearTarget = false;
        int64_t seekTarget = -1;
        uint64_t seekEpoch = 0;
        if (pendingSeekPts_.load(std::memory_order_acquire) >= 0) {
            workerSeeking_.store(true, std::memory_order_release);
            std::lock_guard<std::mutex> lock(mutex_);
            seekTarget = pendingSeekPts_.exchange(-1);
            seekNearTarget = pendingSeekNear_.exchange(false);
            seekEpoch = pendingSeekEpoch_;
        }
        if (seekTarget >= 0) {
            performWorkerSeek(static_cast<TimeNs>(seekTarget), seekNearTarget, seekEpoch);
            workerSeeking_.store(false, std::memory_order_release);
            cvCaller_.notify_all();
            continue;
        }
        workerSeeking_.store(false, std::memory_order_release);

        Picture recycled;
        while (recycleQueue_.tryPop(recycled)) {
            if (workerPool_.size() < 16) {
                workerPool_.push_back(std::move(recycled));
            }
        }

        // Moved out of the deque only once the ring has accepted it: taking it
        // out first and putting it back on failure is what dropped a picture
        // every time the ring was full, since the copy left behind is a husk.
        while (!workerStaged_.empty()) {
            if (!decodedQueue_.tryPush(std::move(workerStaged_.front()))) break;
            workerStaged_.pop_front();
        }

        // Ahead of what has been asked for is a reason to stop, exactly as a
        // full ring is: see `decodeCeiling_` for what reads that as a signal.
        // A picture of the next round is as far on as the whole of this one.
        const uint64_t shown = epoch_.load(std::memory_order_acquire);
        const TimeNs before = workerEpoch_ == shown + 1 ? duration_.load() : 0;
        const bool aheadEnough =
            workerNewestPts_ >= 0 &&
            before + workerNewestPts_ > decodeCeiling_.load(std::memory_order_relaxed);
        const bool over = epochsOver_.load(std::memory_order_relaxed) > workerEpoch_;
        if (over && workerStaged_.empty() && workerEpoch_ == shown && duration_ > 0 &&
            looping_.load(std::memory_order_relaxed)) {
            beginNextRound();
            continue;
        }

        if (workerStaged_.empty() && !aheadEnough &&
            decodedQueue_.sizeApprox() < decodedQueue_.capacity() &&
            !over) {
            bool changed = false;
            pumpOneWorker(&changed);
            cvCaller_.notify_all();
        } else {
            std::unique_lock<std::mutex> lock(mutex_);
            workerIdle_ = true;
            cvCaller_.notify_all();
            if (!stopWorker_.load(std::memory_order_relaxed) &&
                pendingSeekPts_.load(std::memory_order_relaxed) == -1 &&
                !flushRequested_.load(std::memory_order_relaxed)) {
                // The caller notifies on every advance, seek and wait, so this
                // is only the backstop — and it is a per-element poll, on a
                // timeline that holds one element per clip near the playhead.
                cvWorker_.wait_for(lock, std::chrono::milliseconds(5));
            }
            workerIdle_ = false;
        }
    }
}

} // namespace bro::video
