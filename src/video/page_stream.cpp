#include "video/page_stream.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

namespace bro::video {

namespace {

constexpr size_t kMostPictures = 150u * 1024 * 1024, kMostSound = 20u * 1024 * 1024;   // bytes in a buffer
constexpr TimeNs kNear = 500'000'000;     // a start this far after what is asked for will do
constexpr TimeNs kApart = 500'000'000;    // appended frames further apart are of two groups
constexpr TimeNs kBehind = 2'000'000'000; // what is kept of what has been played

struct Registry {
    std::mutex mutex;
    std::map<std::string, std::weak_ptr<PageStream>> byName;
    uint64_t next = 1;
};
Registry& registry() {
    static Registry r;
    return r;
}

TimeNs shownUntil(const MediaPacket& p) { return p.pts + p.duration; }

std::vector<StreamRange> common(const std::vector<StreamRange>& a, const std::vector<StreamRange>& b) {
    std::vector<StreamRange> out;
    for (size_t i = 0, k = 0; i < a.size() && k < b.size();) {
        const TimeNs start = std::max(a[i].start, b[k].start), end = std::min(a[i].end, b[k].end);
        if (start < end) out.push_back({start, end});
        a[i].end < b[k].end ? ++i : ++k;
    }
    return out;
}

} // namespace

// ── Names ───────────────────────────────────────────────────────────────────

PageStream::PageStream() : duration_(std::numeric_limits<double>::quiet_NaN()) {}

std::shared_ptr<PageStream> PageStream::create(std::string url) {
    std::shared_ptr<PageStream> s(new PageStream());
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    s->key_ = "bro-page-stream:" + std::to_string(r.next++);
    r.byName[s->key_] = s;
    r.byName[std::move(url)] = s;
    return s;
}

std::shared_ptr<PageStream> PageStream::find(const std::string& name) {
    std::shared_ptr<PageStream> s;
    {
        Registry& r = registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        if (const auto it = r.byName.find(name); it != r.byName.end()) s = it->second.lock();
    }
    // (Outside of the registry's lock: the last reference to it may end here.)
    return s && s->key_ != name && s->attached() ? nullptr : s;
}

void PageStream::revoke(const std::string& url) {
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.byName.erase(url);
}

void PageStream::name(const std::shared_ptr<PageStream>& stream, const std::string& url) {
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.byName[url] = stream;
}

PageStream::~PageStream() {
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    // Its own names, and any others that name nothing by now.
    std::erase_if(r.byName, [](const auto& entry) { return entry.second.expired(); });
}

// ── Buffers ─────────────────────────────────────────────────────────────────

PageStream::Buffer* PageStream::bufferOf(int id) {
    const auto it = buffers_.find(id);
    return it == buffers_.end() ? nullptr : &it->second;
}
const PageStream::Buffer* PageStream::bufferOf(int id) const {
    const auto it = buffers_.find(id);
    return it == buffers_.end() ? nullptr : &it->second;
}

int PageStream::addBuffer(const std::string& type) {
    auto parser = makeSegmentParser(type);
    if (!parser) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    const int id = nextBuffer_++;
    buffers_[id].parser = std::move(parser);
    return id;
}

void PageStream::removeBuffer(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    buffers_.erase(id);
}

bool PageStream::changeType(int id, const std::string& type) {
    auto parser = makeSegmentParser(type);
    std::lock_guard<std::mutex> lock(mutex_);
    Buffer* b = bufferOf(id);
    if (!parser || !b) return false;
    b->parser = std::move(parser);
    for (Track& t : b->tracks) t.running = false, t.needsKey = true;
    return true;
}

void PageStream::resetParser(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    Buffer* b = bufferOf(id);
    if (!b) return;
    b->parser->reset();
    b->offered = {};
    for (Track& t : b->tracks) t.running = false, t.needsKey = true;
    if (b->rules.sequence) b->rules.place = b->groupEnd;
}

AppendRules PageStream::rules(int id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Buffer* b = bufferOf(id);
    return b ? b->rules : AppendRules{};
}

void PageStream::setRules(int id, const AppendRules& rules) {
    std::lock_guard<std::mutex> lock(mutex_);
    Buffer* b = bufferOf(id);
    if (!b) return;
    const bool becomes = rules.sequence && !b->rules.sequence;
    b->rules = rules;
    if (becomes && rules.place < 0) b->rules.place = b->groupEnd;
}

bool PageStream::described(int id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Buffer* b = bufferOf(id);
    return b && b->described;
}

// ── Appending ───────────────────────────────────────────────────────────────

/// What the parser gives, into the buffer it is of. Within the stream's lock.
class PageStream::Taker final : public SegmentSink {
public:
    Taker(PageStream& stream, Buffer& buffer) : stream_(stream), buffer_(buffer) {}
    bool tracks(const std::vector<TrackInfo>& infos, TimeNs length, std::string& why) override {
        return stream_.takeTracks(buffer_, infos, length, why);
    }
    void packet(MediaPacket&& p) override { stream_.takePacket(buffer_, std::move(p)); }

private:
    PageStream& stream_;
    Buffer& buffer_;
};

bool PageStream::offer(int id, const uint8_t* data, size_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    Buffer* b = bufferOf(id);
    if (!b) return true;   // (append() says so)
    const bool pictures = b->tracks.empty() || std::any_of(b->tracks.begin(), b->tracks.end(), [](const Track& t) { return t.info->kind == TrackKind::Video; });
    const size_t most = pictures ? kMostPictures : kMostSound;
    if (b->bytes + size > most) makeRoom(*b, size);
    if (b->bytes > 0 && b->bytes + size > most) return false;
    b->offered.assign(data, data + size);
    return true;
}

bool PageStream::append(int id, std::string& why) {
    std::lock_guard<std::mutex> lock(mutex_);
    Buffer* b = bufferOf(id);
    if (!b) {
        why = "the buffer was removed";
        return false;
    }
    const std::vector<uint8_t> bytes = std::exchange(b->offered, {});
    if (bytes.empty()) return true;
    Taker taker(*this, *b);
    if (!b->parser->feed(bytes.data(), bytes.size(), taker)) {
        why = b->parser->error();
        b->parser->reset();
        return false;
    }
    // It is at least as long as what is in it.
    const double end = static_cast<double>(b->groupEnd) / 1e9;
    if (end > duration_) duration_ = end;
    return true;
}

bool PageStream::midway(int id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Buffer* b = bufferOf(id);
    return b && b->parser->midway();
}

bool PageStream::takeTracks(Buffer& b, const std::vector<TrackInfo>& infos, TimeNs length, std::string& why) {
    if (infos.empty()) {
        why = "it has no picture or sound";
        return false;
    }
    for (const TrackInfo& t : infos) {
        if (t.codec != Codec::Other && t.codec != Codec::Unknown) continue;
        if (why.empty()) why = "track " + std::to_string(t.id) + " is of a codec that is not decoded here: " + t.codecName;
        return false;
    }
    if (b.described) {
        // The same tracks as before, whatever they are described as now.
        bool same = infos.size() == b.tracks.size();
        std::vector<bool> used(b.tracks.size(), false);
        std::vector<size_t> places;
        for (size_t i = 0; same && i < infos.size(); ++i) {
            size_t k = 0;
            const auto fits = [&](size_t at) { return !used[at] && b.tracks[at].info->kind == infos[i].kind; };
            while (k < b.tracks.size() && !(fits(k) && b.tracks[k].from == infos[i].id)) ++k;
            if (k == b.tracks.size())
                for (k = 0; k < b.tracks.size() && !fits(k);) ++k;
            same = k < b.tracks.size();
            if (same) used[k] = true;
            places.push_back(k);
        }
        if (!same) {
            why = "its tracks are not those the buffer began with";
            return false;
        }
        for (size_t i = 0; i < infos.size(); ++i) {
            Track& t = b.tracks[places[i]];
            auto info = std::make_shared<TrackInfo>(infos[i]);
            t.from = info->id;
            info->id = t.info->id;
            info->durationNs = 0;
            t.info = std::move(info);
            t.needsKey = true;
        }
    } else {
        for (const TrackInfo& one : infos) {
            auto info = std::make_shared<TrackInfo>(one);
            Track t;
            t.from = info->id;
            info->id = nextTrack_++;
            info->durationNs = 0;   // the element knows how long it all is
            t.info = std::move(info);
            b.tracks.push_back(std::move(t));
        }
        b.described = true;
    }
    if (std::isnan(duration_)) duration_ = length > 0 ? static_cast<double>(length) / 1e9 : std::numeric_limits<double>::infinity();
    return true;
}

/// "Coded frame processing", with a group ended by a jump in time of half a
/// second at least: pictures recorded from a screen come as they change.
void PageStream::takePacket(Buffer& b, MediaPacket&& p) {
    Track* t = nullptr;
    for (Track& one : b.tracks)
        if (one.from == p.trackId) t = &one;
    if (!t || !p.data) return;
    const TimeNs shown = p.pts, decoded = p.dts;
    const TimeNs lasts = std::max<TimeNs>(p.duration, 1);
    for (;;) {
        if (b.rules.sequence && b.rules.place >= 0) {
            b.rules.offset = b.rules.place - shown;
            b.groupEnd = b.rules.place;
            b.rules.place = -1;
            for (Track& one : b.tracks) one.running = false, one.needsKey = true;
        }
        p.pts = shown + b.rules.offset;
        p.dts = decoded + b.rules.offset;
        if (!t->running) break;
        const TimeNs on = p.dts - t->lastDecoded;
        if (on >= 0 && on <= std::max({2 * t->lastLasted, 2 * lasts, kApart})) break;
        for (Track& one : b.tracks) one.running = false, one.needsKey = true;
        if (!b.rules.sequence) {
            b.groupEnd = p.pts;
            break;
        }
        b.rules.place = b.groupEnd;
    }

    const TimeNs end = p.pts + lasts;
    // (A codec's own sound before the start is cut off as it is played.)
    if ((p.pts < b.rules.from && b.rules.from > 0) || end > b.rules.until || end <= 0) {
        t->needsKey = true;
        return;
    }
    if (t->needsKey) {
        if (!p.keyframe) return;
        t->needsKey = false;
        t->lastFrame = t->group = 0;
    }

    const uint64_t number = nextFrame_++;
    if (p.keyframe) t->group = number;
    if (!t->running) {
        // What is shown when it begins stays, up to there: only what begins within it goes.
        drop(b, *t, p.pts, end, t->group);
    } else if (t->highest <= p.pts) {
        drop(b, *t, t->highest, end, t->group);
    }

    Frame f;
    f.before = p.keyframe ? 0 : t->lastFrame;
    f.group = t->group;
    p.duration = lasts;
    p.trackId = t->info->id;
    p.codec = t->info->codec;
    p.described = t->info;
    b.bytes += p.data->size() + (p.alpha ? p.alpha->size() : 0);
    t->reordered = std::max(t->reordered, std::max(p.pts - p.dts, p.dts - p.pts));
    t->longest = std::max(t->longest, lasts);
    t->highest = t->running ? std::max(t->highest, end) : end;
    t->running = true;
    t->lastDecoded = p.dts;
    t->lastLasted = lasts;
    t->lastFrame = number;
    t->rangesKnown = false;
    b.groupEnd = std::max(b.groupEnd, end);
    const Key key{p.dts, number};
    f.packet = std::move(p);
    t->frames.emplace(key, std::move(f));
}

PageStream::Frames::iterator PageStream::erase(Buffer& b, Track& t, Frames::iterator it) {
    const MediaPacket& p = it->second.packet;
    b.bytes -= std::min(b.bytes, p.data->size() + (p.alpha ? p.alpha->size() : 0));
    t.rangesKnown = false;
    return t.frames.erase(it);
}

void PageStream::drop(Buffer& b, Track& t, TimeNs from, TimeNs until, uint64_t but) {
    if (until <= from) return;
    // Decoded no earlier, and no later, than that.
    const TimeNs first = from - t.reordered;
    const TimeNs last = until > INT64_MAX - t.reordered ? INT64_MAX : until + t.reordered;
    uint64_t broken = 0;   // the group being gone through whose rest cannot be decoded
    for (auto it = t.frames.lower_bound({first, 0}); it != t.frames.end();) {
        const Frame& f = it->second;
        if (f.group == broken && broken) {
            it = erase(b, t, it);
            continue;
        }
        if (it->first.first >= last) {
            if (!broken || f.group == but) break;
            if (f.packet.keyframe) break;
            ++it;
            continue;
        }
        const bool within = f.packet.pts >= from && f.packet.pts < until;
        if (within && (!but || f.group != but)) {
            // Sound stands alone; a picture is what others are made from.
            if (f.packet.kind == TrackKind::Video) broken = f.group;
            it = erase(b, t, it);
        } else {
            ++it;
        }
    }
}

void PageStream::remove(int id, TimeNs from, TimeNs until) {
    std::lock_guard<std::mutex> lock(mutex_);
    Buffer* b = bufferOf(id);
    if (!b) return;
    for (Track& t : b->tracks) {
        // To where it can go on from.
        TimeNs to = until;
        if (until != INT64_MAX) {
            to = INT64_MAX;
            for (const auto& [key, f] : t.frames)
                if (f.packet.keyframe && f.packet.pts >= until) to = std::min(to, f.packet.pts);
        }
        const uint64_t group = t.group;
        drop(*b, t, from, to, 0);
        if (group && t.frames.find({t.lastDecoded, t.lastFrame}) == t.frames.end()) t.needsKey = true;
    }
}

/// What was played goes first, whole groups at a time.
void PageStream::makeRoom(Buffer& b, size_t coming) {
    const size_t most = b.tracks.size() == 1 && b.tracks[0].info->kind == TrackKind::Audio ? kMostSound : kMostPictures;
    for (Track& t : b.tracks) {
        while (b.bytes + coming > most && !t.frames.empty()) {
            const uint64_t group = t.frames.begin()->second.group;
            auto stop = t.frames.begin();
            TimeNs end = 0;
            for (; stop != t.frames.end() && stop->second.group == group; ++stop) end = std::max(end, shownUntil(stop->second.packet));
            if (end > played_ - kBehind || group == t.group) break;
            for (auto it = t.frames.begin(); it != stop;) it = erase(b, t, it);
        }
    }
}

// ── What is there ───────────────────────────────────────────────────────────

const std::vector<StreamRange>& PageStream::rangesOf(Track& t) const {
    if (t.rangesKnown) return t.ranges;
    t.rangesKnown = true;
    t.ranges.clear();
    std::vector<StreamRange> all;
    all.reserve(t.frames.size());
    for (const auto& [key, f] : t.frames) all.push_back({std::max<TimeNs>(0, f.packet.pts), shownUntil(f.packet)});
    std::sort(all.begin(), all.end(), [](const StreamRange& a, const StreamRange& b) { return a.start < b.start; });
    // Times are rounded, and a frame may be missing: that is no gap.
    const TimeNs slack = std::max<TimeNs>(2 * t.longest, 50'000'000);
    for (const StreamRange& r : all) {
        if (!t.ranges.empty() && r.start <= t.ranges.back().end + slack) t.ranges.back().end = std::max(t.ranges.back().end, r.end);
        else t.ranges.push_back(r);
    }
    return t.ranges;
}

std::vector<StreamRange> PageStream::rangesOf(const Buffer& b) const {
    TimeNs highest = 0;
    auto& tracks = const_cast<Buffer&>(b).tracks;
    for (Track& t : tracks)
        if (!rangesOf(t).empty()) highest = std::max(highest, t.ranges.back().end);
    std::vector<StreamRange> out;
    bool first = true;
    for (Track& t : tracks) {
        std::vector<StreamRange> r = rangesOf(t);
        if (ended_ && !r.empty()) r.back().end = highest;
        out = first ? std::move(r) : common(out, r);
        first = false;
    }
    return out;
}

std::vector<StreamRange> PageStream::allRanges() const {
    const TimeNs highest = highestLocked();
    std::vector<StreamRange> out;
    bool first = true;
    for (const auto& [id, b] : buffers_) {
        std::vector<StreamRange> r = rangesOf(b);
        if (ended_ && !r.empty()) r.back().end = highest;
        out = first ? std::move(r) : common(out, r);
        first = false;
    }
    return out;
}

TimeNs PageStream::highestLocked() const {
    TimeNs highest = 0;
    for (auto& [id, b] : buffers_)
        for (Track& t : b.tracks)
            if (!rangesOf(t).empty()) highest = std::max(highest, t.ranges.back().end);
    return highest;
}

TimeNs PageStream::highestEnd() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return highestLocked();
}

TimeNs PageStream::latestStart() const {
    std::lock_guard<std::mutex> lock(mutex_);
    TimeNs latest = 0;
    for (const auto& [id, b] : buffers_)
        for (const Track& t : b.tracks)
            for (const auto& [key, f] : t.frames) latest = std::max(latest, f.packet.pts);
    return latest;
}

std::vector<StreamRange> PageStream::buffered(int id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Buffer* b = bufferOf(id);
    return b ? rangesOf(*b) : std::vector<StreamRange>{};
}

std::vector<StreamRange> PageStream::buffered() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return allRanges();
}

bool PageStream::holds(TimeNs at, TimeNs ahead) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<StreamRange> all = allRanges();
    for (size_t i = 0; i < all.size(); ++i) {
        if (at < all[i].start - kNear || at >= all[i].end) continue;
        return all[i].end - at > ahead || (ended_ && i + 1 == all.size());
    }
    return ended_ && (all.empty() || at >= all.back().end);
}

// ── The whole ───────────────────────────────────────────────────────────────

double PageStream::duration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return duration_;
}
void PageStream::setDuration(double seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    duration_ = seconds;
}
void PageStream::end() {
    std::lock_guard<std::mutex> lock(mutex_);
    ended_ = true;
    duration_ = static_cast<double>(highestLocked()) / 1e9;
}
void PageStream::reopen() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ended_) ++reopened_;
    ended_ = false;
}
void PageStream::failWith(int code) {
    std::lock_guard<std::mutex> lock(mutex_);
    ended_ = true;
    failure_ = code;
    failureTold_ = false;
}
void PageStream::setLiveRange(StreamRange range) {
    std::lock_guard<std::mutex> lock(mutex_);
    live_ = range;
}
StreamRange PageStream::liveRange() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return live_;
}
int PageStream::attachments() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return attachments_;
}
int PageStream::looks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return looks_;
}
bool PageStream::failureTold() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return failureTold_;
}
double PageStream::ahead() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<StreamRange> all = allRanges();
    for (size_t i = 0; i < all.size(); ++i) {
        if (played_ < all[i].start - kNear || played_ >= all[i].end) continue;
        if (ended_ && i + 1 == all.size()) return std::numeric_limits<double>::infinity();
        return static_cast<double>(all[i].end - played_) / 1e9;
    }
    return ended_ && (all.empty() || played_ >= all.back().end) ? std::numeric_limits<double>::infinity() : 0.0;
}
void PageStream::attach(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    attached_ = on;
    played_ = 0;
    if (!on) return;
    ++attachments_;
    buffers_.clear();
    duration_ = std::numeric_limits<double>::quiet_NaN();
    live_ = {};
    chosen_.reset();
    failure_ = 0;
    failureTold_ = ended_ = false;
}
bool PageStream::attached() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return attached_;
}
bool PageStream::described() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !buffers_.empty() && std::all_of(buffers_.begin(), buffers_.end(), [](const auto& b) { return b.second.described; });
}
std::vector<TrackInfo> PageStream::tracks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TrackInfo> out;
    for (const auto& [id, b] : buffers_)
        for (const Track& t : b.tracks) out.push_back(*t.info);
    return out;
}
std::vector<TrackInfo> PageStream::tracks(int id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TrackInfo> out;
    if (const Buffer* b = bufferOf(id))
        for (const Track& t : b->tracks) out.push_back(*t.info);
    return out;
}
void PageStream::choose(StreamChoice choice) {
    std::lock_guard<std::mutex> lock(mutex_);
    chosen_ = std::move(choice);
}
std::optional<StreamChoice> PageStream::chosen() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return chosen_;
}
bool PageStream::ended() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ended_;
}
int PageStream::failure() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ++looks_;
    if (failure_) failureTold_ = true;
    return failure_;
}
int PageStream::reopened() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return reopened_;
}
void PageStream::playedTo(TimeNs at) {
    std::lock_guard<std::mutex> lock(mutex_);
    played_ = at;
}

} // namespace bro::video
