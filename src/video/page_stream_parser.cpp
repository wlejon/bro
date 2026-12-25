#include "video/page_stream_parser.h"

#include "video/mp4_boxes.h"
#include "video/mp4_demuxer.h"
#include "video/webm_format.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <iterator>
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
    void skip(size_t n) {
        n = std::min(n, size());
        at_ += n;
        passed_ += n;
    }
    /// How many were read in all.
    uint64_t passed() const { return passed_; }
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
    uint64_t passed_ = 0;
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
    bool midway() const override {
        if (!inCluster_) return false;
        // Of a cluster that does not say where it ends, within one of its elements.
        return clusterEnd_ ? in_.passed() < clusterEnd_ : in_.size() > 0 || passing_ > 0;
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
                clusterEnd_ = h.unknown ? 0 : in_.passed() + h.size;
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
    uint64_t clusterEnd_ = 0;    // as in_.passed() counts; 0: not said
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
    bool midway() const override {
        if (!ready_) return false;
        if (!fragment_.empty()) return true;
        if (in_.size() < 8) return false;
        const uint8_t* p = in_.data() + 4;
        return p[0] == 'm' && p[1] == 'o' && p[2] == 'o' && p[3] == 'f';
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

/// AAC in ADTS frames, one after another, with tags and a radio's greeting between them passed over.
class AdtsParser final : public SegmentParser {
public:
    bool feed(const uint8_t* data, size_t size, SegmentSink& sink) override {
        in_.add(data, size);
        const bool ok = read(sink);
        in_.trim();
        return ok;
    }
    void reset() override {
        in_.clear();
        passing_ = 0;
    }
    bool midway() const override { return in_.size() > 0 && in_.data()[0] == 0xff; }

private:
    bool read(SegmentSink& sink) {
        for (;;) {
            if (passing_ && !in_.passOver(passing_)) return true;
            const uint8_t* p = in_.data();
            const size_t n = in_.size();
            if (n < 7) return true;
            if (p[0] == 'I' && p[1] == 'D' && p[2] == '3') {
                if (n < 10) return true;
                passing_ = 10 + (uint64_t(p[6] & 0x7f) << 21 | uint64_t(p[7] & 0x7f) << 14 | uint64_t(p[8] & 0x7f) << 7 | (p[9] & 0x7f)) +
                           (p[5] & 0x10 ? 10 : 0);
                continue;
            }
            if (p[0] == 'T' && p[1] == 'A' && p[2] == 'G') {
                passing_ = 128;
                continue;
            }
            if (p[0] == 'I' && p[1] == 'C' && p[2] == 'Y' && p[3] == ' ') {
                static constexpr uint8_t kEnd[] = {'\r', '\n', '\r', '\n'};
                const uint8_t* end = std::search(p, p + n, std::begin(kEnd), std::end(kEnd));
                if (end == p + n) return n < 65536 || fail("a greeting with no end");
                passing_ = static_cast<uint64_t>(end - p) + 4;
                continue;
            }
            if (p[0] != 0xff || (p[1] & 0xf6) != 0xf0) return fail("the bytes are no AAC in ADTS");
            const size_t header = p[1] & 1 ? 7 : 9;
            const size_t length = static_cast<size_t>(p[3] & 3) << 11 | static_cast<size_t>(p[4]) << 3 | p[5] >> 5;
            if (length <= header) return fail("an ADTS frame with nothing in it");
            if (p[6] & 3) return fail("an ADTS frame of several blocks");
            if (n < length) return true;
            if (!describe(p, sink)) return false;

            MediaPacket packet;
            packet.trackId = 1;
            packet.codec = Codec::AAC;
            packet.kind = TrackKind::Audio;
            packet.keyframe = true;
            packet.pts = packet.dts = timeOf(frames_);
            packet.duration = timeOf(++frames_) - packet.pts;
            packet.data = std::make_shared<std::vector<uint8_t>>(p + header, p + length);
            in_.skip(length);
            sink.packet(std::move(packet));
        }
    }

    /// The track, where this frame is not of the last one's kind.
    bool describe(const uint8_t* p, SegmentSink& sink) {
        static constexpr uint32_t kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
        const int object = (p[2] >> 6) + 1, rate = (p[2] >> 2) & 15, channels = (p[2] & 1) << 2 | p[3] >> 6;
        std::vector<uint8_t> config = {static_cast<uint8_t>(object << 3 | rate >> 1),
                                       static_cast<uint8_t>((rate & 1) << 7 | channels << 3)};
        if (config == config_) return true;
        if (rate >= static_cast<int>(std::size(kRates)) || !channels) return fail("an ADTS frame of no known rate or channels");
        start_ = timeOf(frames_);
        frames_ = 0;
        rate_ = kRates[rate];
        config_.clear();
        TrackInfo track;
        track.id = 1;
        track.kind = TrackKind::Audio;
        track.codec = Codec::AAC;
        track.codecName = "aac";
        track.sampleRate = kRates[rate];
        track.channels = channels == 7 ? 8 : static_cast<uint32_t>(channels);
        track.codecPrivate = config;
        std::string why;
        if (!sink.tracks({track}, 0, why)) return fail(why);
        config_ = std::move(config);
        return true;
    }

    TimeNs timeOf(int64_t frames) const {
        if (!rate_) return start_;
        const int64_t samples = frames * 1024;
        return start_ + samples / rate_ * 1'000'000'000 + samples % rate_ * 1'000'000'000 / rate_;
    }

    Pending in_;
    std::vector<uint8_t> config_;
    uint64_t passing_ = 0;       // of a tag
    TimeNs start_ = 0;           // of the frames of this kind
    int64_t frames_ = 0;
    int64_t rate_ = 0;
};

std::string containerOf(const std::string& type) {
    std::string base = type.substr(0, type.find(';'));
    std::erase_if(base, [](unsigned char c) { return std::isspace(c) != 0; });
    for (char& c : base) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return base;
}

} // namespace

bool saysNoTimes(const std::string& type) { return containerOf(type) == "audio/aac"; }

std::unique_ptr<SegmentParser> makeSegmentParser(const std::string& type) {
    const std::string base = containerOf(type);
    if (base == "audio/aac") return std::make_unique<AdtsParser>();
    if (base == "video/webm" || base == "audio/webm") return std::make_unique<WebmParser>();
    if (base == "video/mp4" || base == "audio/mp4") return std::make_unique<Mp4Parser>();
    return nullptr;
}

} // namespace bro::video
