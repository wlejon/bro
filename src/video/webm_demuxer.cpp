#include "video/webm_demuxer.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace bro::video {

using mkv::Element;
using mkv::Head;
using mkv::HeadRead;

namespace {

constexpr uint64_t kMostHeader = 64ull * 1024 * 1024;    // of an element that is read whole
constexpr uint64_t kMostBlock = 80ull * 1024 * 1024;
constexpr size_t kMostSeeks = 256, kMostCues = 1'000'000;
constexpr uint64_t kMostSteps = 8'000'000;               // elements looked at to find the clusters
constexpr size_t kLooked = 64 * 1024;

} // namespace

// ── The elements ────────────────────────────────────────────────────────────

bool WebMDemuxer::head(uint64_t at, uint64_t end, Head& out) {
    if (at >= end) return false;
    uint8_t p[mkv::kMostHead];
    const size_t n = static_cast<size_t>(std::min<uint64_t>(sizeof p, end - at));
    return bytes_->read(at, p, n) && mkv::readHead(p, n, out) == HeadRead::Ok;
}

/// The body of the element at `at`; what a file cut short still has of it.
bool WebMDemuxer::load(uint64_t at, const Head& h, std::vector<uint8_t>& into) {
    const uint64_t body = at + h.length;
    if (h.unknown || body > end_) return false;
    const uint64_t n = std::min(h.size, end_ - body);
    if (n > kMostHeader) return false;
    into.resize(static_cast<size_t>(n));
    return bytes_->read(body, into.data(), into.size());
}

bool WebMDemuxer::wanted(uint32_t id) const {
    switch (id) {
        case mkv::kInfo: case mkv::kTracks: case mkv::kCues: case mkv::kChapters: case mkv::kTags:
            return std::find(taken_.begin(), taken_.end(), id) == taken_.end();
        default: return false;
    }
}

void WebMDemuxer::take(uint32_t id, const std::vector<uint8_t>& bytes) {
    taken_.push_back(id);
    const Element e(bytes);
    switch (id) {
        case mkv::kInfo: readWebmInfo(e, header_); break;
        case mkv::kTracks: readWebmTracks(e, header_); break;
        case mkv::kCues: readCues(e); break;
        case mkv::kChapters: readWebmChapters(e, header_); break;
        case mkv::kTags: readWebmTags(e, header_); break;
        default: break;
    }
}

/// Their times are in ticks, whose length the file says before them or after.
void WebMDemuxer::readCues(Element cues) {
    uint32_t id = 0;
    Element point, e, v;
    while (cues.next(id, point)) {
        if (id != mkv::kCuePoint) continue;
        uint64_t ticks = 0;
        const size_t from = cues_.size();
        while (point.next(id, e)) {
            if (id == mkv::kCueTime) {
                ticks = e.number();
            } else if (id == mkv::kCuePositions && cues_.size() < kMostCues) {
                Cue c;
                bool placed = false;
                while (e.next(id, v)) {
                    if (id == mkv::kCueTrack) c.track = static_cast<uint32_t>(v.number());
                    else if (id == mkv::kCueCluster && v.number() < end_ - segment_) {
                        c.at = segment_ + v.number();
                        placed = true;
                    }
                }
                if (placed) cues_.push_back(c);
            }
        }
        for (size_t i = from; i < cues_.size(); ++i)
            cues_[i].time = static_cast<TimeNs>(std::min<uint64_t>(ticks, uint64_t(1) << 60));
    }
}

// ── Opening ─────────────────────────────────────────────────────────────────

bool WebMDemuxer::open(const std::string& path) {
    lastError_.clear();
    auto bytes = openMediaBytes(path);
    return bytes && open(std::move(bytes));
}

bool WebMDemuxer::open(std::unique_ptr<MediaBytes> bytes) {
    *this = WebMDemuxer();
    bytes_ = std::move(bytes);
    if (!bytes_) return false;
    end_ = bytes_->size();

    Head h;
    std::vector<uint8_t> body;
    if (!head(0, end_, h) || h.id != mkv::kHeader || h.size > 4096 || !load(0, h, body)) return false;
    uint32_t id = 0;
    Element header(body), e;
    std::string kind = "matroska";
    while (header.next(id, e))
        if (id == mkv::kDocType) kind = e.text();
    if (kind != "webm" && kind != "matroska") return false;

    uint64_t at = h.length + h.size;
    for (;; at += h.length + h.size) {
        if (!head(at, end_, h) || (h.unknown && h.id != mkv::kSegment)) {
            lastError_ = "it ends before its segment begins";
            return false;
        }
        if (h.id == mkv::kSegment) break;
    }
    segment_ = at + h.length;
    if (!h.unknown) end_ = std::min(end_, segment_ + h.size);

    // What is said before the first cluster, and where the rest of it is.
    struct Place {
        uint32_t id = 0;
        uint64_t at = 0;
    };
    std::vector<Place> places;
    const auto readPlaces = [&](Element seekHead) {
        Element seek, v;
        while (seekHead.next(id, seek) && places.size() < kMostSeeks) {
            if (id != mkv::kSeek) continue;
            Place p;
            uint64_t where = std::numeric_limits<uint64_t>::max();
            while (seek.next(id, v)) {
                if (id == mkv::kSeekId) p.id = static_cast<uint32_t>(v.number());
                else if (id == mkv::kSeekPosition) where = v.number();
            }
            if (where >= end_ - segment_) continue;
            p.at = segment_ + where;
            places.push_back(p);
        }
    };
    first_ = end_;
    for (at = segment_; head(at, end_, h); at += h.length + h.size) {
        if (h.id == mkv::kCluster) {
            first_ = at;
            break;
        }
        if (h.unknown) break;
        if (h.id == mkv::kSeekHead) {
            if (load(at, h, body)) readPlaces(Element(body));
        } else if (wanted(h.id) && load(at, h, body)) {
            take(h.id, body);
        }
    }
    for (size_t i = 0; i < places.size(); ++i) {
        const Place p = places[i];
        if (!(wanted(p.id) || (p.id == mkv::kSeekHead && i < 8)) || !head(p.at, end_, h) || h.id != p.id || !load(p.at, h, body)) continue;
        if (p.id == mkv::kSeekHead) readPlaces(Element(body));
        else take(p.id, body);
    }

    if (header_.tracks.empty()) {
        lastError_ = "it has no picture or sound";
        return false;
    }
    lastError_ = header_.trouble;
    if (header_.duration <= 0) measure();
    enter(first_);
    for (WebmTrack& t : header_.tracks) {
        t.info.durationNs = header_.duration;
        infos_.push_back(t.info);
    }
    return true;
}

// ── The clusters ────────────────────────────────────────────────────────────

/// Where the next cluster's id is written, from `at` on; the end when nowhere.
uint64_t WebMDemuxer::clusterFrom(uint64_t at) {
    static constexpr uint8_t kId[4] = {0x1F, 0x43, 0xB6, 0x75};
    std::vector<uint8_t> part;
    while (at < end_ && end_ - at >= 4) {
        part.resize(static_cast<size_t>(std::min<uint64_t>(kLooked, end_ - at)));
        if (!bytes_->read(at, part.data(), part.size())) return end_;
        const auto found = std::search(part.begin(), part.end(), std::begin(kId), std::end(kId));
        if (found != part.end()) return at + static_cast<uint64_t>(found - part.begin());
        at += part.size() - 3;
    }
    return end_;
}

bool WebMDemuxer::recover() {
    enter(clusterFrom(pos_ + 1));
    return pos_ < end_;
}

void WebMDemuxer::enter(uint64_t at) {
    pos_ = at;
    clusterEnd_ = 0;
    openCluster_ = false;
    clusterTicks_ = 0;
}

void WebMDemuxer::findClusters() {
    if (clustersFound_) return;
    clustersFound_ = true;
    Head h;
    std::vector<uint8_t> body;
    uint64_t steps = 0;
    for (uint64_t at = first_; at < end_ && steps++ < kMostSteps;) {
        const bool read = head(at, end_, h);
        if (!read || (h.unknown && h.id != mkv::kCluster && h.id != mkv::kSegment)) {
            at = clusterFrom(at + 1);
            continue;
        }
        const uint64_t from = at + h.length;
        if (h.id == mkv::kSegment) {
            at = from;
            continue;
        }
        if (h.id != mkv::kCluster) {
            if (wanted(h.id) && load(at, h, body)) take(h.id, body);
            at = from + h.size;
            continue;
        }
        // Its time is its first element but for a checksum; where its size is
        // not known, its end is where its last element's is.
        const uint64_t end = h.unknown ? end_ : std::min(end_, from + h.size);
        const bool open = h.unknown;
        uint64_t in = from;
        bool timed = false;
        for (Head e; in < end && (open || !timed) && steps++ < kMostSteps && head(in, end, e); in += e.length + e.size) {
            if (e.unknown || (open && mkv::besideClusters(e.id))) break;
            if (e.id != mkv::kClusterTime || timed || e.size > 8 || !load(in, e, body)) continue;
            Cluster c;
            c.at = at;
            timed = true;
            if (header_.time(static_cast<int64_t>(std::min<uint64_t>(Element(body).number(), uint64_t(1) << 60)), c.time)) clusters_.push_back(c);
        }
        at = open ? in : end;
    }
}

/// A recording that was streamed does not say how long it is: to where its last cluster ends.
void WebMDemuxer::measure() {
    findClusters();
    if (clusters_.empty()) return;
    enter(clusters_.back().at);
    if (!step()) return;
    while (clusterEnd_ && step()) {
        for (const MediaPacket& p : ready_) header_.duration = std::max(header_.duration, p.pts + p.duration - p.discard);
        ready_.clear();
    }
    ready_.clear();
}

bool WebMDemuxer::hasKey(const Cluster& cluster, uint32_t track, TimeNs pts) {
    enter(cluster.at);
    if (!step()) return false;
    bool found = false;
    while (!found && clusterEnd_ && step()) {
        for (const MediaPacket& p : ready_) found = found || (p.trackId == track && p.keyframe && p.pts <= pts);
        ready_.clear();
    }
    ready_.clear();
    return found;
}

// ── Reading ─────────────────────────────────────────────────────────────────

void WebMDemuxer::setActiveTracks(const std::vector<uint32_t>& trackIds) {
    active_ = trackIds;
    all_ = false;
}

bool WebMDemuxer::active(uint32_t track) const {
    return all_ || std::find(active_.begin(), active_.end(), track) != active_.end();
}

bool WebMDemuxer::step() {
    if (pos_ >= end_) return false;
    if (clusterEnd_ && pos_ >= clusterEnd_) {
        enter(pos_);
        return true;
    }
    Head h;
    if (!head(pos_, clusterEnd_ ? clusterEnd_ : end_, h)) return recover();
    const uint64_t body = pos_ + h.length;

    if (!clusterEnd_) {
        if (h.id == mkv::kCluster) {
            clusterEnd_ = h.unknown ? end_ : std::min(end_, body + h.size);
            openCluster_ = h.unknown;
            clusterTicks_ = 0;
            pos_ = body;
            return true;
        }
        if (h.id == mkv::kSegment) {   // one recording after another
            pos_ = body;
            return true;
        }
        if (h.unknown) return recover();
        pos_ = body + h.size;
        return true;
    }

    if (openCluster_ && mkv::besideClusters(h.id)) {
        enter(pos_);
        return true;
    }
    if (h.unknown || h.size > clusterEnd_ - body) return recover();
    if (h.id == mkv::kSimpleBlock || h.id == mkv::kGroup) {
        if (h.size > kMostBlock) return recover();
        // A block of a track nobody reads is known by its first byte.
        uint8_t track = 0;
        if (h.id == mkv::kSimpleBlock && !all_ && h.size && bytes_->read(body, &track, 1) && track & 0x80 && !active(track & 0x7f)) {
            pos_ = body + h.size;
            return true;
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(h.size));
        if (!bytes_->read(body, bytes.data(), bytes.size())) {
            lastError_ = "a block could not be read";
            pos_ = end_;
            return false;
        }
        readWebmBlock(Element(bytes), h.id == mkv::kGroup, clusterTicks_, header_, ready_);
    } else if (h.id == mkv::kClusterTime && h.size <= 8) {
        uint8_t p[8];
        if (bytes_->read(body, p, static_cast<size_t>(h.size)))
            clusterTicks_ = static_cast<int64_t>(std::min<uint64_t>(Element(p, static_cast<size_t>(h.size)).number(), uint64_t(1) << 60));
    }
    pos_ = body + h.size;
    return true;
}

bool WebMDemuxer::readPacket(MediaPacket& out) {
    if (!bytes_) return false;
    for (;;) {
        while (!ready_.empty()) {
            MediaPacket p = std::move(ready_.front());
            ready_.pop_front();
            if (!active(p.trackId)) continue;
            if (awaitsKey_ == p.trackId) {
                if (!p.keyframe) continue;
                awaitsKey_ = 0;
            }
            out = std::move(p);
            return true;
        }
        if (!step()) return false;
    }
}

bool WebMDemuxer::seekTo(TimeNs pts) {
    if (!bytes_ || header_.tracks.empty()) return false;
    ready_.clear();
    awaitsKey_ = 0;

    const TrackInfo* lead = &header_.tracks.front().info;
    for (const WebmTrack& t : header_.tracks)
        if (t.info.kind == TrackKind::Video) {
            lead = &t.info;
            break;
        }
    const bool picture = lead->kind == TrackKind::Video && active(lead->id);
    TimeNs lies = 0;
    if (!picture)
        for (const WebmTrack& t : header_.tracks)
            if (active(t.info.id)) lies = std::max(lies, t.preRoll);
    const TimeNs target = std::max<TimeNs>(0, pts - lies);

    const Cue* best = nullptr;
    TimeNs bestTime = 0;
    for (const Cue& c : cues_) {
        TimeNs time = 0;
        if (c.track != lead->id || !header_.time(c.time, time)) continue;
        // The last at or before it, or the first of all.
        const bool better = !best || (time <= target ? bestTime > target || time >= bestTime : bestTime > target && time < bestTime);
        if (!better) continue;
        best = &c;
        bestTime = time;
    }
    Head h;
    if (best && head(best->at, end_, h) && h.id == mkv::kCluster) {
        enter(best->at);
        return true;
    }

    findClusters();
    size_t at = 0;
    for (size_t i = 0; i < clusters_.size(); ++i)
        if (clusters_[i].time <= target) at = i;
    if (picture) {
        for (size_t i = at + 1; i-- > 0 && i < clusters_.size();) {
            if (!hasKey(clusters_[i], lead->id, target)) continue;
            at = i;
            awaitsKey_ = lead->id;
            break;
        }
        if (!awaitsKey_) at = 0;
    }
    enter(clusters_.empty() ? first_ : clusters_[at].at);
    return true;
}

} // namespace bro::video
