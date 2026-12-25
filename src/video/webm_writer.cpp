#include "video/webm_writer.h"

#include "video/webm_format.h"

#include <algorithm>
#include <bit>
#include <string>
#include <utility>

namespace bro::video {

namespace {

using Bytes = std::vector<uint8_t>;

constexpr int64_t kLongest = 20000, kLongestSound = 5000;   // ms in a cluster
constexpr size_t kLargest = 8u * 1024 * 1024;

void putBig(Bytes& out, uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void putId(Bytes& out, uint32_t id) { putBig(out, id, id > 0xffffff ? 4 : id > 0xffff ? 3 : id > 0xff ? 2 : 1); }

/// In as few bytes as hold it.
void putSize(Bytes& out, uint64_t size) {
    int n = 1;
    while (n < 8 && size >= (uint64_t(1) << (7 * n)) - 1) ++n;
    putBig(out, size | uint64_t(1) << (7 * n), n);
}

void putBytes(Bytes& out, uint32_t id, const uint8_t* data, size_t size) {
    putId(out, id);
    putSize(out, size);
    out.insert(out.end(), data, data + size);
}
void putBytes(Bytes& out, uint32_t id, const Bytes& body) { putBytes(out, id, body.data(), body.size()); }
void putText(Bytes& out, uint32_t id, const std::string& s) { putBytes(out, id, reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

void putUint(Bytes& out, uint32_t id, uint64_t v) {
    const int n = std::max(1, (static_cast<int>(std::bit_width(v)) + 7) / 8);
    putId(out, id);
    putSize(out, static_cast<uint64_t>(n));
    putBig(out, v, n);
}
void putFloat(Bytes& out, uint32_t id, float v) {
    putId(out, id);
    putSize(out, 4);
    putBig(out, std::bit_cast<uint32_t>(v), 4);
}
void putDouble(Bytes& out, uint32_t id, double v) {
    putId(out, id);
    putSize(out, 8);
    putBig(out, std::bit_cast<uint64_t>(v), 8);
}

/// Nothing, `n` bytes of it (2 to 128) in all.
void putVoid(Bytes& out, size_t n) {
    putId(out, mkv::kVoid);
    putSize(out, n - 2);
    out.insert(out.end(), n - 2, uint8_t{0});
}

constexpr size_t kSeekEntry = 21, kDurationEntry = 11;

/// Always kSeekEntry long, wherever it points.
void putSeek(Bytes& out, uint32_t id, uint64_t at) {
    Bytes e;
    putId(e, mkv::kSeekId);
    putSize(e, 4);
    putBig(e, id, 4);
    putId(e, mkv::kSeekPosition);
    putSize(e, 8);
    putBig(e, at, 8);
    putBytes(out, mkv::kSeek, e);
}

const char* nameOf(Codec codec) {
    switch (codec) {
        case Codec::VP8: return "V_VP8";
        case Codec::VP9: return "V_VP9";
        case Codec::AV1: return "V_AV1";
        case Codec::H264: return "V_MPEG4/ISO/AVC";
        case Codec::H265: return "V_MPEGH/ISO/HEVC";
        case Codec::Opus: return "A_OPUS";
        case Codec::Vorbis: return "A_VORBIS";
        case Codec::AAC: return "A_AAC";
        case Codec::MP3: return "A_MPEG/L3";
        case Codec::FLAC: return "A_FLAC";
        default: return "";
    }
}

bool ofWebm(Codec codec) {
    return codec == Codec::VP8 || codec == Codec::VP9 || codec == Codec::AV1 || codec == Codec::Opus || codec == Codec::Vorbis;
}

Bytes colourOf(const WriterTrack& t) {
    const PictureColour& said = t.info.colour;
    const HdrGrade& hdr = t.info.hdr;
    Bytes c;
    putUint(c, mkv::kMatrix, said.matrix);
    if (t.bits > 8) {
        putUint(c, mkv::kBits, static_cast<uint64_t>(t.bits));
        putUint(c, mkv::kSubsamplingX, 1);   // 4:2:0
        putUint(c, mkv::kSubsamplingY, 1);
    }
    putUint(c, mkv::kRange, said.fullRange ? 2 : 1);
    putUint(c, mkv::kTransfer, said.transfer);
    putUint(c, mkv::kPrimaries, said.primaries);
    if (hdr.light()) {
        putUint(c, mkv::kMaxCll, hdr.maxContentLight);
        putUint(c, mkv::kMaxFall, hdr.maxAverageLight);
    }
    if (hdr.mastering()) {
        Bytes m;
        const float places[] = {hdr.red[0], hdr.red[1], hdr.green[0], hdr.green[1], hdr.blue[0], hdr.blue[1], hdr.white[0], hdr.white[1]};
        for (uint32_t i = 0; i < 8; ++i) putFloat(m, mkv::kRedX + i, places[i]);
        putFloat(m, mkv::kLuminanceMax, hdr.maxLuminance);
        putFloat(m, mkv::kLuminanceMin, hdr.minLuminance);
        putBytes(c, mkv::kMastering, m);
    }
    return c;
}

} // namespace

Bytes WebmWriter::trackEntries() const {
    Bytes all, out;
    for (const WriterTrack& track : tracks_) {
        const TrackInfo& info = track.info;
        const bool picture = info.kind == TrackKind::Video;
        Bytes t, of;
        putUint(t, mkv::kTrackNumber, info.id);
        putUint(t, mkv::kTrackUid, info.id);
        putUint(t, mkv::kTrackType, picture ? 1 : 2);
        putUint(t, mkv::kLacing, 0);
        if (!info.language.empty()) putText(t, mkv::kLanguage, info.language);
        putText(t, mkv::kCodecId, nameOf(info.codec));
        if (!info.codecPrivate.empty()) putBytes(t, mkv::kCodecPrivate, info.codecPrivate);
        if (track.frameDuration > 0) putUint(t, mkv::kDefaultDuration, static_cast<uint64_t>(track.frameDuration));
        if (picture) {
            if (info.alpha) putUint(t, 0x55EE, 1);   // the highest id of its additions
            putUint(of, mkv::kWidth, info.width);
            putUint(of, mkv::kHeight, info.height);
            if (info.alpha) putUint(of, mkv::kAlphaMode, 1);
            putBytes(of, mkv::kColour, colourOf(track));
            if (info.rotationDegrees) {   // a flat picture, rolled about the way it faces
                Bytes p;
                putUint(p, mkv::kProjectionType, 0);
                putFloat(p, mkv::kPoseYaw, 0);
                putFloat(p, mkv::kPosePitch, 0);
                putFloat(p, mkv::kPoseRoll, static_cast<float>(info.rotationDegrees));
                putBytes(of, mkv::kProjection, p);
            }
            putBytes(t, mkv::kVideo, of);
        } else {
            if (track.delay > 0) putUint(t, mkv::kCodecDelay, static_cast<uint64_t>(track.delay));
            if (info.codec == Codec::Opus) putUint(t, mkv::kSeekPreRoll, 80'000'000);
            putDouble(of, mkv::kRate, info.sampleRate);
            putUint(of, mkv::kChannels, info.channels);
            putBytes(t, mkv::kAudio, of);
        }
        putBytes(all, mkv::kTrack, t);
    }
    putBytes(out, mkv::kTracks, all);
    return out;
}

void WebmWriter::begin() {
    begun_ = true;
    const bool webm = std::all_of(tracks_.begin(), tracks_.end(), [](const WriterTrack& t) { return ofWebm(t.info.codec); });
    Bytes h, out;
    putUint(h, 0x4286, 1);
    putUint(h, 0x42F7, 1);
    putUint(h, 0x42F2, 4);
    putUint(h, 0x42F3, 8);
    putText(h, mkv::kDocType, webm ? "webm" : "matroska");
    putUint(h, 0x4287, 4);
    putUint(h, 0x4285, 2);
    putBytes(out, mkv::kHeader, h);
    putId(out, mkv::kSegment);
    putBig(out, 0x01ffffffffffffff, 8);   // of a size not known yet
    segment_ = out.size();

    Bytes info, infoBody;
    putUint(infoBody, mkv::kTimeScale, 1'000'000);   // times are in milliseconds
    putText(infoBody, mkv::kMuxer, "bro");
    putText(infoBody, mkv::kWriter, "bro");
    putVoid(infoBody, kDurationEntry);
    putBytes(info, mkv::kInfo, infoBody);

    // Where things are: what is not known yet is left empty.
    constexpr size_t kSeekHeadSize = 5 + 3 * kSeekEntry;
    Bytes seeks;
    putSeek(seeks, mkv::kInfo, kSeekHeadSize);
    putSeek(seeks, mkv::kTracks, kSeekHeadSize + info.size());
    putVoid(seeks, kSeekEntry);
    putBytes(out, mkv::kSeekHead, seeks);
    cuePlace_ = out.size() - kSeekEntry;
    out.insert(out.end(), info.begin(), info.end());
    durationPlace_ = out.size() - kDurationEntry;
    const Bytes entries = trackEntries();
    out.insert(out.end(), entries.begin(), entries.end());
    out_.write(out);
}

void WebmWriter::add(const MediaPacket& p) {
    if (!p.data) return;
    const bool picture = p.kind == TrackKind::Video;
    const bool hasPicture = std::any_of(tracks_.begin(), tracks_.end(), [](const WriterTrack& t) { return t.info.kind == TrackKind::Video; });
    const int64_t ms = std::max<int64_t>(0, p.pts / 1'000'000), in = ms - clusterMs_;
    if (open_ && ((picture && p.keyframe) || in >= (hasPicture ? kLongest : kLongestSound) || in < -kLongest || cluster_.size() > kLargest)) endCluster();
    if (!begun_) begin();
    if (!open_) {
        open_ = true;
        clusterMs_ = ms;
        if (p.keyframe && picture == hasPicture) cues_.push_back({ms, out_.size() - segment_});
    }

    Bytes block;
    block.reserve(p.data->size() + 12);
    putSize(block, p.trackId);
    putBig(block, static_cast<uint64_t>(ms - clusterMs_), 2);
    // A Block of a group says whether it is a key by what it refers to.
    const bool group = p.discard > 0 || p.alpha;
    block.push_back(p.keyframe && !group ? 0x80 : 0x00);
    block.insert(block.end(), p.data->begin(), p.data->end());
    if (!group) {
        putBytes(cluster_, mkv::kSimpleBlock, block);
        return;
    }
    Bytes g;
    putBytes(g, mkv::kBlock, block);
    if (p.alpha) {
        Bytes additions, more;
        putUint(more, mkv::kAddId, 1);
        putBytes(more, mkv::kAdditional, *p.alpha);
        putBytes(additions, mkv::kMore, more);
        putBytes(g, mkv::kAdditions, additions);
    }
    if (!p.keyframe) putBytes(g, mkv::kReference, Bytes{0xff});   // the one before
    if (p.discard > 0) {
        putId(g, mkv::kDiscard);
        putSize(g, 8);
        putBig(g, static_cast<uint64_t>(p.discard), 8);
    }
    putBytes(cluster_, mkv::kGroup, g);
}

void WebmWriter::endCluster() {
    if (!open_) return;
    open_ = false;
    Bytes time, head;
    putUint(time, mkv::kClusterTime, static_cast<uint64_t>(clusterMs_));
    putId(head, mkv::kCluster);
    putSize(head, time.size() + cluster_.size());
    head.insert(head.end(), time.begin(), time.end());
    out_.write(head);
    out_.write(cluster_);
    cluster_.clear();
}

Bytes WebmWriter::take() {
    endCluster();
    if (!begun_) return {};
    taken_ = true;
    return out_.take();
}

bool WebmWriter::finish(TimeNs length) {
    endCluster();
    if (!begun_) {
        if (!out_.isFile()) return true;   // nothing was recorded
        begin();
    }
    if (taken_) return true;

    const uint64_t index = out_.size() - segment_;
    if (!cues_.empty()) {
        const auto lead = std::find_if(tracks_.begin(), tracks_.end(), [](const WriterTrack& t) { return t.info.kind == TrackKind::Video; });
        const uint32_t track = lead == tracks_.end() ? tracks_.front().info.id : lead->info.id;
        Bytes all, out;
        for (const Cue& cue : cues_) {
            Bytes point, where;
            putUint(point, mkv::kCueTime, static_cast<uint64_t>(cue.ms));
            putUint(where, mkv::kCueTrack, track);
            putUint(where, mkv::kCueCluster, cue.at);
            putBytes(point, mkv::kCuePositions, where);
            putBytes(all, mkv::kCuePoint, point);
        }
        putBytes(out, mkv::kCues, all);
        out_.write(out);
        Bytes place;
        putSeek(place, mkv::kCues, index);
        out_.rewrite(cuePlace_, place);
    }
    if (length > 0) {
        Bytes duration;
        putDouble(duration, mkv::kDuration, static_cast<double>(length) / 1e6);
        out_.rewrite(durationPlace_, duration);
    }
    Bytes size;
    putBig(size, uint64_t(1) << 56 | (out_.size() - segment_), 8);
    out_.rewrite(segment_ - 8, size);
    if (!out_.isFile()) return out_.ok();
    return closed();
}

} // namespace bro::video
