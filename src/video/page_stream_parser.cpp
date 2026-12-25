#include "video/page_stream_parser.h"

#include "video/mp4_boxes.h"
#include "video/mp4_demuxer.h"
#include "video/webm_format.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <map>
#include <utility>

namespace bro::video {

namespace {

constexpr uint64_t kMostElement = 512ull * 1024 * 1024;   // what is kept until it is whole
constexpr TimeNs kGuess = 33'333'333;                     // a picture nothing says the length of

/// The bytes that came, less those that were read.
class Pending {
public:
    void add(const uint8_t* data, size_t n) { bytes_.insert(bytes_.end(), data, data + n); }
    const uint8_t* data() const { return bytes_.data() + at_; }
    size_t size() const { return bytes_.size() - at_; }
    void skip(size_t n) { at_ += std::min(n, size()); }
    void clear() {
        bytes_.clear();
        at_ = 0;
    }
    void trim() {
        bytes_.erase(bytes_.begin(), bytes_.begin() + static_cast<std::ptrdiff_t>(at_));
        at_ = 0;
    }
    /// Passes over `left` bytes, or as many as there are. True once none is left.
    bool passOver(uint64_t& left) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(left, size()));
        skip(n);
        left -= n;
        return left == 0;
    }

private:
    std::vector<uint8_t> bytes_;
    size_t at_ = 0;
};

class WebmParser final : public SegmentParser {
public:
    bool feed(const uint8_t* data, size_t size, SegmentSink& sink) override {
        in_.add(data, size);
        const bool ok = read(sink);
        // The last of each track lasts as long as the one before it did.
        for (auto& [id, held] : held_)
            if (held.packet.data) give(held, held.lasted > 0 ? held.lasted : guess(held.packet), sink);
        in_.trim();
        return ok;
    }
    void reset() override {
        in_.clear();
        held_.clear();
        passing_ = 0;
        inCluster_ = false;
    }

private:
    struct Held {
        MediaPacket packet;
        TimeNs lasted = 0;
    };

    TimeNs guess(const MediaPacket& p) const {
        const WebmTrack* t = header_.track(p.trackId);
        return t && t->info.frameRate > 0 ? static_cast<TimeNs>(1e9 / t->info.frameRate) : kGuess;
    }

    static void give(Held& held, TimeNs lasts, SegmentSink& sink) {
        held.lasted = held.packet.duration = lasts;
        sink.packet(std::exchange(held.packet, {}));
    }

    /// A packet whose length is not said lasts until the next of its track.
    void take(MediaPacket&& p, SegmentSink& sink) {
        Held& held = held_[p.trackId];
        if (held.packet.data) {
            const TimeNs until = p.pts - held.packet.pts;
            give(held, until > 0 && until < 10'000'000'000 ? until : held.lasted > 0 ? held.lasted : guess(held.packet), sink);
        }
        if (p.duration > 0) {
            held.lasted = p.duration;
            sink.packet(std::move(p));
        } else {
            held.packet = std::move(p);
        }
    }

    bool read(SegmentSink& sink) {
        for (;;) {
            if (passing_ && !in_.passOver(passing_)) return true;
            mkv::Head h;
            const mkv::HeadRead got = mkv::readHead(in_.data(), in_.size(), h);
            if (got == mkv::HeadRead::Short) return true;
            if (got == mkv::HeadRead::Bad) return fail("the bytes are no WebM");
            if (!begun_ && h.id != mkv::kHeader) return fail("a WebM stream begins with its header");
            if (inCluster_ && mkv::besideClusters(h.id)) inCluster_ = false;

            if (h.id == mkv::kSegment || h.id == mkv::kCluster) {
                in_.skip(h.length);
                inCluster_ = h.id == mkv::kCluster;
                if (inCluster_ && header_.tracks.empty()) return fail("a cluster came before the tracks it is of");
                clusterTicks_ = 0;
                continue;
            }
            if (h.unknown) return fail("an element of no known size");
            const bool wanted = h.id == mkv::kHeader || h.id == mkv::kInfo || h.id == mkv::kTracks ||
                                (inCluster_ && (h.id == mkv::kClusterTime || h.id == mkv::kSimpleBlock || h.id == mkv::kGroup));
            if (!wanted) {
                in_.skip(h.length);
                passing_ = h.size;
                continue;
            }
            if (h.size > kMostElement) return fail("an element too large to be one");
            if (in_.size() - h.length < h.size) return true;
            in_.skip(h.length);
            const mkv::Element body(in_.data(), static_cast<size_t>(h.size));
            if (!element(h.id, body, sink)) return false;
            in_.skip(static_cast<size_t>(h.size));
        }
    }

    bool element(uint32_t id, mkv::Element body, SegmentSink& sink) {
        switch (id) {
            case mkv::kHeader:
                begun_ = true;
                header_ = {};
                return true;
            case mkv::kInfo:
                header_.duration = 0;
                readWebmInfo(body, header_);
                return true;
            case mkv::kTracks: {
                header_.tracks.clear();
                header_.trouble.clear();
                held_.clear();
                readWebmTracks(body, header_);
                std::vector<TrackInfo> all;
                for (const WebmTrack& t : header_.tracks) all.push_back(t.info);
                std::string why = header_.trouble;
                return sink.tracks(all, header_.duration, why) || fail(why);
            }
            case mkv::kClusterTime:
                clusterTicks_ = static_cast<int64_t>(std::min<uint64_t>(body.number(), uint64_t(1) << 60));
                return true;
            default: break;
        }
        std::deque<MediaPacket> got;
        if (!readWebmBlock(body, id == mkv::kGroup, clusterTicks_, header_, got)) return fail("a damaged block");
        for (MediaPacket& p : got) take(std::move(p), sink);
        return true;
    }

    Pending in_;
    WebmHeader header_;
    std::map<uint32_t, Held> held_;
    uint64_t passing_ = 0;       // of an element that is of no use here
    int64_t clusterTicks_ = 0;
    bool begun_ = false, inCluster_ = false;
};

class Mp4Parser final : public SegmentParser {
public:
    bool feed(const uint8_t* data, size_t size, SegmentSink& sink) override {
        in_.add(data, size);
        const bool ok = read(sink);
        in_.trim();
        return ok;
    }
    void reset() override {
        in_.clear();
        fragment_.clear();
        passing_ = 0;
    }

private:
    bool read(SegmentSink& sink) {
        for (;;) {
            if (passing_ && !in_.passOver(passing_)) return true;
            if (in_.size() < 8) return true;
            Mp4Boxes head(in_.data(), std::min<size_t>(in_.size(), 16));
            uint64_t size = head.u32();
            const uint32_t type = head.u32();
            size_t length = 8;
            if (size == 1) {
                if (in_.size() < 16) return true;
                size = head.u64();
                length = 16;
            }
            for (const int shift : {24, 16, 8, 0})
                if (const uint32_t c = type >> shift & 0xff; c < 0x20 || (c > 0x7e && c != 0xa9)) return fail("the bytes are no MP4");
            if (size < length) return fail("a box of no known size");

            const bool moov = type == fourcc("moov"), moof = type == fourcc("moof"), mdat = type == fourcc("mdat");
            // Of a fragment everything is kept until its data is whole: its places count from its start.
            const bool kept = moov || moof || (!fragment_.empty());
            if (!kept) {
                if (mdat && !ready_) return fail("an MP4 that is not in fragments: its data came before its header");
                in_.skip(length);
                passing_ = size - length;
                continue;
            }
            if (size > kMostElement) return fail("a box too large to be one");
            if (in_.size() < size) return true;
            const uint8_t* at = in_.data();
            const size_t whole = static_cast<size_t>(size);
            if (moov) {
                if (!header(std::vector<uint8_t>(at + length, at + whole), sink)) return false;
            } else {
                if (!ready_) return fail("a fragment came before the header it is of");
                if (moof) {
                    fragment_.clear();
                    moof_.assign(at + length, at + whole);
                }
                if (fragment_.size() + whole > kMostElement) return fail("a fragment too large to be one");
                fragment_.insert(fragment_.end(), at, at + whole);
                if (mdat) give(sink);
            }
            in_.skip(whole);
        }
    }

    bool header(const std::vector<uint8_t>& moov, SegmentSink& sink) {
        fragment_.clear();
        if (!Mp4Boxes(moov.data(), moov.size()).find(fourcc("mvex")).left()) return fail("an MP4 that is not in fragments");
        ready_ = demux_.begin(moov);
        std::string why = demux_.lastError();
        if (!ready_) return fail(why);
        return sink.tracks(demux_.tracks(), demux_.movieDuration(), why) || fail(why);
    }

    void give(SegmentSink& sink) {
        std::vector<MediaPacket> packets;
        demux_.fragment(moof_, 0, std::make_unique<MemoryBytes>(std::exchange(fragment_, {})), packets);
        for (MediaPacket& p : packets) {
            if (p.duration <= 0) p.duration = p.kind == TrackKind::Video ? kGuess : kGuess / 2;
            sink.packet(std::move(p));
        }
    }

    Pending in_;
    Mp4Demuxer demux_;
    std::vector<uint8_t> moof_, fragment_;   // the body of a moof, and all from its start on
    uint64_t passing_ = 0;
    bool ready_ = false;
};

} // namespace

std::unique_ptr<SegmentParser> makeSegmentParser(const std::string& type) {
    std::string base = type.substr(0, type.find(';'));
    std::erase_if(base, [](unsigned char c) { return std::isspace(c) != 0; });
    for (char& c : base) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (base == "video/webm" || base == "audio/webm") return std::make_unique<WebmParser>();
    if (base == "video/mp4" || base == "audio/mp4") return std::make_unique<Mp4Parser>();
    return nullptr;
}

} // namespace bro::video
