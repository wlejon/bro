#include "net/rtc/media/frame_buffer.h"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr Micros kAskEvery = 200'000;       // for a key frame; the asking may be lost, too
constexpr Micros kPatience = 300'000;       // past its time, for a picture that others need
constexpr size_t kMostPictures = 300;
constexpr size_t kGiven = 32;
constexpr int64_t kAnother = 90'000 * 60;   // timestamps this far apart are of two streams

constexpr Micros kBin = 5'000;
constexpr float kFade = 0.995f, kOnTime = 0.97f;
constexpr Micros kWindow = 5'000'000;
constexpr Micros kMargin = 5'000;
constexpr Micros kMostWait = 600'000;

Micros usOf(int64_t ticks) { return ticks * 100 / 9; }

/// A counter of `bits` in whole numbers, near the last one.
int64_t unwrap(std::optional<int64_t>& seen, uint32_t value, int bits) {
    const int64_t round = int64_t{1} << bits;
    int64_t whole = value;
    if (seen) {
        whole = *seen - (*seen & (round - 1)) + value;
        if (whole - *seen > round / 2) whole -= round;
        else if (*seen - whole > round / 2) whole += round;
    }
    if (!seen || whole > *seen) seen = whole;
    return whole;
}

}  // namespace

// --- Arriving ---

void FrameBuffer::insert(const RtpPacket& packet, Micros now) {
    if (!given_.empty() && std::abs(timestamps_.peek(packet.timestamp) - given_.back().timestamp) > kAnother) {
        // The sender began anew, with other numbers.
        const FrameBufferStats stats = stats_;
        const Micros extra = extra_;
        *this = FrameBuffer(kind_);
        stats_ = stats;
        extra_ = extra;
    }
    heard_ = true;
    const int64_t sequence = sequences_.take(packet.sequence);
    auto d = VideoDescriptor::read(kind_, packet.payload);
    // Where a picture begins may only be seen when the packet before is there.
    const auto lookAfter = [&] {
        if (kind_ != VideoPayload::H264 && kind_ != VideoPayload::Av1) return;
        for (auto& [timestamp, p] : pictures_)
            if (!p.parts.empty() && p.parts.begin()->first == sequence + 1) look(timestamp, p, now);
    };
    if (!d) {
        empty_.insert(sequence);
        if (empty_.size() > 256) empty_.erase(empty_.begin());
        lookAfter();
        return;
    }
    const int64_t timestamp = timestamps_.take(packet.timestamp);
    if (!given_.empty() && timestamp <= given_.back().timestamp) return;  // too late
    const auto [it, fresh] = pictures_.try_emplace(timestamp);
    Picture& p = it->second;
    if (fresh) p.firstAt = now;
    if (p.whole) return;
    describe(packet, *d, p);
    if (d->picture) p.number = unwrap(numberSeen_, *d->picture, d->pictureBits);
    if (d->spatial.value_or(0) == 0) {
        if (d->base) p.base = unwrap(baseSeen_, *d->base, 8);
        if (d->temporal) {
            p.temporal = *d->temporal;
            p.layered = d->base.has_value();
        }
        p.sync = p.sync || d->sync;
        p.key = p.key || d->key;
        if (!d->back.empty()) p.back = d->back;
    }
    Part part;
    // (Of the lowest layer: the others go on from the one below.)
    part.start = d->start && d->spatial.value_or(0) == 0;
    part.perhaps = d->perhaps;
    part.marker = packet.marker;
    part.payload.assign(packet.payload.begin() + static_cast<std::ptrdiff_t>(d->size), packet.payload.end());
    if (!p.parts.try_emplace(sequence, std::move(part)).second) return;
    look(timestamp, p, now);
    lookAfter();
    if (pictures_.size() > kMostPictures) {
        drop(pictures_.end());
        needKey_ = true;
    }
}

bool FrameBuffer::isWhole(const Picture& p) const {
    const auto& [from, first] = *p.parts.begin();
    if (!p.parts.rbegin()->second.marker) return false;
    if (p.parts.rbegin()->first - from + 1 != static_cast<int64_t>(p.parts.size())) return false;
    return first.start || (first.perhaps && endsBefore(from));
}

/// Whether the packet before this one is known to be of another picture, or of none.
bool FrameBuffer::endsBefore(int64_t sequence) const {
    const int64_t before = sequence - 1;
    return empty_.contains(before) ||
           std::any_of(given_.begin(), given_.end(), [&](const Given& g) { return g.lastSequence == before; }) ||
           std::any_of(pictures_.begin(), pictures_.end(), [&](const auto& p) { return p.second.parts.contains(before); });
}

void FrameBuffer::look(int64_t timestamp, Picture& p, Micros now) {
    if (p.whole || !isWhole(p)) return;
    p.whole = true;
    p.wholeAt = now;
    ++stats_.received;
    measure(timestamp, now);
}

/// What the dependency descriptor says, where the payload itself says little.
void FrameBuffer::describe(const RtpPacket& packet, VideoDescriptor& d, Picture& p) {
    if (packet.dependencies.empty() || (kind_ != VideoPayload::H264 && kind_ != VideoPayload::Av1)) return;
    const std::optional<FrameDependency> f = dependencies_.read(packet.dependencies);
    if (!f) return;
    // (The lowest layer may be left out on the way: then another is the first.)
    d.start = f->start && f->spatial == 0;
    d.perhaps = f->start;
    d.key = d.key || (f->structure && f->back.empty());
    p.temporal = f->temporal;
    const int64_t number = unwrap(frameSeen_, f->number, 16);
    if (std::find(p.frames.begin(), p.frames.end(), number) != p.frames.end()) return;
    p.frames.push_back(number);
    for (const uint16_t back : f->back) p.needs.push_back(number - back);
}

void FrameBuffer::measure(int64_t timestamp, Micros now) {
    const Micros transit = now - usOf(timestamp);
    if (!measured_ || transit < least_ - 30 * kWindow || transit > least_ + 30 * kWindow) {
        measured_ = true;
        windowStart_ = now;
        least_ = leastWas_ = transit;
        lateness_.fill(0);
    } else if (now - windowStart_ > kWindow) {
        // Two windows, so that clocks which drift apart are followed.
        windowStart_ = now;
        leastWas_ = least_;
        least_ = transit;
    }
    least_ = std::min(least_, transit);
    const Micros late = transit - std::min(least_, leastWas_);
    float all = 0;
    for (float& n : lateness_) all += n *= kFade;
    lateness_[static_cast<size_t>(std::clamp<Micros>(late / kBin, 0, static_cast<Micros>(kBins) - 1))] += 1;
    all += 1;
    float below = 0;
    size_t enough = 0;
    while (enough + 1 < kBins && (below += lateness_[enough]) < all * kOnTime) ++enough;
    // Up at once, down slowly: a wait that swings is seen.
    const Micros wanted = std::min(static_cast<Micros>(enough + 1) * kBin + kMargin, kMostWait);
    target_ = wanted >= target_ ? wanted : std::max(wanted, target_ - 1'000 - (target_ - wanted) / 100);
    stats_.target = target_ + extra_;
}

Micros FrameBuffer::due(int64_t timestamp) const {
    return std::min(least_, leastWas_) + usOf(timestamp) + target_ + extra_;
}

std::optional<Micros> FrameBuffer::dueOf(uint32_t timestamp) const {
    if (!measured_) return std::nullopt;
    return due(timestamps_.peek(timestamp)) - extra_;
}

std::optional<uint32_t> FrameBuffer::newest() const {
    if (!measured_) return std::nullopt;
    return static_cast<uint32_t>(pictures_.empty() ? given_.empty() ? 0 : given_.back().timestamp : pictures_.rbegin()->first);
}

// --- Leaving ---

// Whether the decoder has had what the picture needs.
bool FrameBuffer::ready(const Picture& p) const {
    if (p.key) return true;
    if (needKey_ || given_.empty()) return false;
    const Given& last = given_.back();
    if (!p.frames.empty()) {
        const auto has = [](const std::vector<int64_t>& all, int64_t n) { return std::find(all.begin(), all.end(), n) != all.end(); };
        return std::all_of(p.needs.begin(), p.needs.end(), [&](int64_t n) {
            return has(p.frames, n) || std::any_of(given_.begin(), given_.end(), [&](const Given& g) { return has(g.frames, n); });
        });
    }
    if (!p.back.empty() && p.number) {
        return std::all_of(p.back.begin(), p.back.end(), [&](uint8_t back) {
            return std::any_of(given_.begin(), given_.end(), [&](const Given& g) { return g.number == *p.number - back; });
        });
    }
    if (p.layered && p.base) {
        // Layer 0 needs the last of layer 0. Another needs the picture of
        // layer 0 it goes with, and all since then that are not above it,
        // unless it says that it does not.
        const int64_t base = p.temporal == 0 ? *p.base - 1 : *p.base;
        const auto from = std::find_if(given_.begin(), given_.end(),
                                       [&](const Given& g) { return g.temporal == 0 && g.base == base; });
        if (from == given_.end()) return false;
        if (p.temporal == 0 || p.sync || !p.number || !from->number) return true;
        for (int64_t n = *from->number + 1; n < *p.number; ++n) {
            const auto had = std::find_if(given_.begin(), given_.end(), [&](const Given& g) { return g.number == n; });
            if (had != given_.end()) continue;
            // It is missing: of a layer above, or one that is needed.
            const auto waits = std::find_if(pictures_.begin(), pictures_.end(),
                                            [&](const auto& o) { return o.second.number == n; });
            if (waits == pictures_.end() || waits->second.temporal <= p.temporal) return false;
        }
        return true;
    }
    if (p.number && last.number) return *p.number == *last.number + 1;
    // By sequence numbers alone; those without a picture count as there.
    for (int64_t s = last.lastSequence + 1; s < p.parts.begin()->first; ++s)
        if (!empty_.contains(s)) return false;
    return true;
}

WholePicture FrameBuffer::take(Pictures::iterator it, Micros now) {
    Picture& p = it->second;
    WholePicture out;
    out.timestamp = static_cast<uint32_t>(it->first);
    out.key = p.key;
    out.number = p.number;
    out.temporal = p.temporal;
    out.layered = p.layered || !p.back.empty() || !p.frames.empty();
    std::vector<ByteView> pieces;
    pieces.reserve(p.parts.size());
    for (const auto& [sequence, part] : p.parts) pieces.push_back(part.payload);
    out.bytes = joinFrame(kind_, pieces);
    given_.push_back({it->first, p.number, p.base, p.temporal, p.parts.rbegin()->first, p.frames});
    if (given_.size() > kGiven) given_.erase(given_.begin());

    ++stats_.given;
    if (p.key) ++stats_.keys;
    stats_.waited += static_cast<double>(now - p.firstAt) / 1e6;
    if (givenAt_ != 0) {
        const double since = static_cast<double>(now - givenAt_);
        if (usual_ > 0 && since > std::max(3 * usual_, usual_ + 150'000)) {
            ++stats_.freezes;
            stats_.frozen += since / 1e6;
        }
        usual_ += (std::min(since, 1e6) - usual_) * (usual_ == 0 ? 1.0 : 0.05);
    }
    givenAt_ = now;
    if (p.key) {
        needKey_ = false;
        askAt_ = 0;
    }
    stuckSince_ = 0;
    stuck_ = false;
    drop(it);
    pictures_.erase(pictures_.begin());
    return out;
}

// Everything before `end`.
void FrameBuffer::drop(Pictures::iterator end) {
    stats_.dropped += static_cast<uint64_t>(std::distance(pictures_.begin(), end));
    pictures_.erase(pictures_.begin(), end);
}

std::optional<WholePicture> FrameBuffer::next(Micros now) {
    if (pictures_.empty()) return std::nullopt;
    // The first that can be decoded. What it passes over is of layers it does
    // not need, or before a key frame; each still has until this one's time.
    const auto first = std::find_if(pictures_.begin(), pictures_.end(),
                                    [&](const auto& p) { return p.second.whole && ready(p.second); });
    if (first != pictures_.end()) {
        if (now < due(first->first)) return std::nullopt;
        return take(first, now);
    }
    if (needKey_) {
        // Only a key frame may still be of use.
        while (!pictures_.empty() && now - pictures_.begin()->second.firstAt > 2 * kPatience) drop(std::next(pictures_.begin()));
        return std::nullopt;
    }
    if (stuckSince_ == 0) stuckSince_ = now;
    // The oldest is not whole, or needs one that has not come.
    const Micros until = std::max(due(pictures_.begin()->first), stuckSince_) + kPatience;
    if (now >= until) stuck_ = true;
    return std::nullopt;
}

void FrameBuffer::lost() {
    needKey_ = true;
    askAt_ = 0;
}

bool FrameBuffer::wantsKeyFrame(Micros now) {
    if ((!needKey_ && !stuck_) || !heard_ || now < askAt_) return false;
    askAt_ = now + kAskEvery;
    return true;
}

Micros FrameBuffer::wake() const {
    if (!heard_) return kNever;
    Micros at = needKey_ || stuck_ ? askAt_ : kNever;
    if (pictures_.empty()) return at;
    const auto first = std::find_if(pictures_.begin(), pictures_.end(),
                                    [&](const auto& p) { return p.second.whole && ready(p.second); });
    if (first != pictures_.end()) return std::min(at, due(first->first));
    if (needKey_) return std::min(at, pictures_.begin()->second.firstAt + 2 * kPatience + 1);
    if (stuck_) return at;
    return std::min(at, std::max(due(pictures_.begin()->first), stuckSince_) + kPatience);
}

}  // namespace bro::net::rtc
