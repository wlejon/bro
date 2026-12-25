#include "video/webm_format.h"

#include "video/audio_decoder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace bro::video {

namespace mkv {

bool besideClusters(uint32_t id) {
    switch (id) {
        case kHeader: case kSegment: case kSeekHead: case kInfo: case kTracks:
        case kCluster: case kCues: case kChapters: case kTags: return true;
        case 0x1941A469: return true;   // attachments
        default: return false;
    }
}

HeadRead readHead(const uint8_t* p, size_t n, Head& out) {
    if (n == 0) return HeadRead::Short;
    const int idBytes = std::countl_zero(p[0]) + 1;
    if (idBytes > 4) return HeadRead::Bad;
    if (n < static_cast<size_t>(idBytes) + 1) return HeadRead::Short;
    out.id = 0;
    for (int i = 0; i < idBytes; ++i) out.id = out.id << 8 | p[i];

    const uint8_t first = p[idBytes];
    const int sizeBytes = std::countl_zero(first) + 1;
    if (sizeBytes > 8) return HeadRead::Bad;
    if (n < static_cast<size_t>(idBytes + sizeBytes)) return HeadRead::Short;
    uint64_t size = first & (0xffu >> sizeBytes);
    for (int i = 1; i < sizeBytes; ++i) size = size << 8 | p[idBytes + i];
    out.length = static_cast<uint32_t>(idBytes + sizeBytes);
    out.unknown = size == (uint64_t(1) << (7 * sizeBytes)) - 1;
    out.size = out.unknown ? 0 : size;
    return HeadRead::Ok;
}

bool Element::next(uint32_t& id, Element& body) {
    Head head;
    if (readHead(p_, left(), head) != HeadRead::Ok) return false;
    p_ += head.length;
    const size_t n = head.unknown ? left() : static_cast<size_t>(std::min<uint64_t>(head.size, left()));
    id = head.id;
    body = Element(p_, n);
    p_ += n;
    return true;
}

uint64_t Element::number() const {
    if (left() > 8) return 0;
    uint64_t v = 0;
    for (const uint8_t* p = p_; p != end_; ++p) v = v << 8 | *p;
    return v;
}

int64_t Element::signedNumber() const {
    const size_t n = left();
    if (n == 0 || n > 8) return 0;
    const int spare = static_cast<int>(64 - 8 * n);
    return static_cast<int64_t>(number() << spare) >> spare;
}

double Element::real() const {
    double v = 0;
    if (left() == 4) v = std::bit_cast<float>(static_cast<uint32_t>(number()));
    else if (left() == 8) v = std::bit_cast<double>(number());
    return std::isfinite(v) ? v : 0;
}

std::string Element::text() const {
    std::string s(reinterpret_cast<const char*>(p_), left());
    if (const size_t zero = s.find('\0'); zero != std::string::npos) s.resize(zero);
    return s;
}

} // namespace mkv

using mkv::Element;

namespace {

constexpr size_t kMostTracks = 128, kMostRemarks = 4096;
constexpr size_t kMostFrame = 64u * 1024 * 1024;

Codec codecOf(const std::string& id, uint64_t bits, std::vector<uint8_t>& priv) {
    static constexpr std::pair<const char*, Codec> kKnown[] = {
        {"V_VP9", Codec::VP9}, {"V_VP8", Codec::VP8}, {"V_AV1", Codec::AV1},
        {"V_MPEG4/ISO/AVC", Codec::H264}, {"V_MPEGH/ISO/HEVC", Codec::H265}, {"V_MPEG2", Codec::MPEG2Video},
        {"V_MPEG4/ISO/ASP", Codec::MPEG4}, {"V_PRORES", Codec::ProRes},
        {"A_OPUS", Codec::Opus}, {"A_VORBIS", Codec::Vorbis}, {"A_AAC", Codec::AAC}, {"A_MPEG/L3", Codec::MP3},
        {"A_FLAC", Codec::FLAC}, {"A_AC3", Codec::AC3}, {"A_EAC3", Codec::EAC3},
    };
    for (const auto& [name, codec] : kKnown)
        if (id == name) return codec;
    if (id.rfind("A_PCM/", 0) == 0) {
        PcmFormat pcm;
        pcm.bits = bits <= 64 ? static_cast<uint8_t>(bits) : 0;
        pcm.floats = id == "A_PCM/FLOAT/IEEE";
        pcm.bigEndian = id == "A_PCM/INT/BIG";
        pcm.offset = !pcm.floats && pcm.bits == 8;
        if (!pcm.valid()) return Codec::Other;
        priv = pcm.bytes();
        return Codec::PCM;
    }
    return Codec::Other;
}

/// A rectangular picture rolled about the way it faces is one that was
/// recorded sideways: how far it is to be turned clockwise. Only quarter turns
/// are (the angle is a float, and a size is swapped or not); a sphere's or a
/// cube's pose is no rotation.
int turnOf(Element projection) {
    uint32_t id = 0;
    Element e;
    uint64_t kind = 0;
    double yaw = 0, pitch = 0, roll = 0;
    while (projection.next(id, e)) {
        if (id == mkv::kProjectionType) kind = e.number();
        else if (id == mkv::kPoseYaw) yaw = e.real();
        else if (id == mkv::kPosePitch) pitch = e.real();
        else if (id == mkv::kPoseRoll) roll = e.real();
    }
    if (kind != 0 || yaw != 0 || pitch != 0 || std::fabs(roll) > 1e6) return 0;
    const long quarter = std::lround(roll / 90);
    if (std::fabs(roll - 90.0 * static_cast<double>(quarter)) > 0.5) return 0;
    return static_cast<int>((quarter % 4 + 4) % 4) * 90;
}

void readColour(Element colour, TrackInfo& t) {
    const auto said = [](uint64_t v) { return v > 0 && v < 256 ? static_cast<uint8_t>(v) : uint8_t{2}; };
    uint32_t id = 0;
    Element e;
    while (colour.next(id, e)) {
        switch (id) {
            case mkv::kPrimaries: t.colour.primaries = said(e.number()); break;
            case mkv::kTransfer: t.colour.transfer = said(e.number()); break;
            case mkv::kMatrix: t.colour.matrix = said(e.number()); break;
            case mkv::kRange: t.colour.fullRange = e.number() == 2; break;
            case mkv::kMaxCll: t.hdr.maxContentLight = static_cast<uint32_t>(std::min<uint64_t>(e.number(), 65535)); break;
            case mkv::kMaxFall: t.hdr.maxAverageLight = static_cast<uint32_t>(std::min<uint64_t>(e.number(), 65535)); break;
            case mkv::kMastering: {
                float* const places[] = {&t.hdr.red[0], &t.hdr.red[1], &t.hdr.green[0], &t.hdr.green[1],
                                         &t.hdr.blue[0], &t.hdr.blue[1], &t.hdr.white[0], &t.hdr.white[1]};
                Element m;
                while (e.next(id, m)) {
                    const float v = static_cast<float>(m.real());
                    if (id >= mkv::kRedX && id < mkv::kRedX + 8) *places[id - mkv::kRedX] = v;
                    else if (id == mkv::kLuminanceMax) t.hdr.maxLuminance = v;
                    else if (id == mkv::kLuminanceMin) t.hdr.minLuminance = v;
                }
                break;
            }
            default: break;
        }
    }
}

/// What was done to a track's frames as they were written.
struct Encodings {
    std::vector<uint8_t> stripped;
    bool encrypted = false;
    bool packed = false;      // by something that is not undone here
};

Encodings readEncodings(Element all) {
    Encodings out;
    uint32_t id = 0;
    Element one, e, c;
    while (all.next(id, one)) {
        if (id != mkv::kEncoding) continue;
        uint64_t kind = 0, scope = 1, how = 0;
        std::vector<uint8_t> bytes;
        while (one.next(id, e)) {
            if (id == mkv::kEncodingType) kind = e.number();
            else if (id == mkv::kEncodingScope) scope = e.number();
            else if (id == mkv::kCompression) {
                while (e.next(id, c)) {
                    if (id == mkv::kCompressionKind) how = c.number();
                    else if (id == mkv::kCompressionBytes) bytes = c.bytes();
                }
            }
        }
        if (kind == 1) out.encrypted = true;
        else if (how != 3) out.packed = true;
        else if (scope & 1) out.stripped = std::move(bytes);
    }
    return out;
}

} // namespace

const WebmTrack* WebmHeader::track(uint64_t number) const {
    for (const WebmTrack& t : tracks)
        if (t.info.id == number) return &t;
    return nullptr;
}

bool WebmHeader::time(int64_t ticks, TimeNs& out) const {
    const auto most = static_cast<int64_t>(uint64_t(std::numeric_limits<int64_t>::max() / 4) / scale);
    if (ticks > most || ticks < -most) return false;
    out = ticks * static_cast<int64_t>(scale);
    return true;
}

void readWebmInfo(Element info, WebmHeader& into) {
    uint32_t id = 0;
    Element e;
    double duration = 0;
    while (info.next(id, e)) {
        if (id == mkv::kTimeScale) {
            const uint64_t v = e.number();
            if (v > 0 && v <= 1'000'000'000'000ull) into.scale = v;
        } else if (id == mkv::kDuration) {
            duration = e.real();
        } else if (id == mkv::kTitle && e.left()) {
            into.remarks.tags.emplace_back("TITLE", e.text());
        }
    }
    const double ns = duration * static_cast<double>(into.scale);
    if (ns > 0 && ns < 4e18) into.duration = static_cast<TimeNs>(ns);
}

void readWebmTracks(Element all, WebmHeader& into) {
    uint32_t id = 0;
    Element entry;
    while (all.next(id, entry) && into.tracks.size() < kMostTracks) {
        if (id != mkv::kTrack) continue;
        WebmTrack t;
        TrackInfo& info = t.info;
        uint64_t number = 0, kind = 0, width = 0, height = 0, channels = 1, bits = 0;
        double rate = 8000;
        Encodings done;
        Element e, v;
        while (entry.next(id, e)) {
            switch (id) {
                case mkv::kTrackNumber: number = e.number(); break;
                case mkv::kTrackType: kind = e.number(); break;
                case mkv::kCodecId: info.codecName = e.text(); break;
                case mkv::kCodecPrivate: info.codecPrivate = e.bytes(); break;
                case mkv::kDefaultDuration: t.frameDuration = static_cast<TimeNs>(std::min<uint64_t>(e.number(), 3'600'000'000'000ull)); break;
                case mkv::kSeekPreRoll: t.preRoll = static_cast<TimeNs>(std::min<uint64_t>(e.number(), 10'000'000'000ull)); break;
                case mkv::kCodecDelay: t.delay = static_cast<TimeNs>(std::min<uint64_t>(e.number(), 10'000'000'000ull)); break;
                case mkv::kLanguage: if (info.language.empty()) info.language = e.text(); break;
                case mkv::kLanguageTag: info.language = e.text(); break;
                case mkv::kEncodings: done = readEncodings(e); break;
                case mkv::kVideo:
                    while (e.next(id, v)) {
                        if (id == mkv::kWidth) width = v.number();
                        else if (id == mkv::kHeight) height = v.number();
                        else if (id == mkv::kAlphaMode) info.alpha = v.number() == 1;
                        else if (id == mkv::kColour) readColour(v, info);
                        else if (id == mkv::kProjection) info.rotationDegrees = turnOf(v);
                    }
                    break;
                case mkv::kAudio:
                    while (e.next(id, v)) {
                        if (id == mkv::kRate) rate = v.real();
                        else if (id == mkv::kChannels) channels = v.number();
                        else if (id == mkv::kBitDepth) bits = v.number();
                    }
                    break;
                default: break;
            }
        }
        if (number == 0 || number > 0xffffffffull || into.track(number)) continue;
        info.id = static_cast<uint32_t>(number);
        if (kind == 1) {
            if (width == 0 || height == 0 || width > 65535 || height > 65535) continue;
            info.kind = TrackKind::Video;
            info.width = static_cast<uint32_t>(width);
            info.height = static_cast<uint32_t>(height);
            if (t.frameDuration > 0) info.frameRate = 1e9 / static_cast<double>(t.frameDuration);
        } else if (kind == 2) {
            if (!(rate > 0) || rate > 384000 || channels == 0 || channels > 32) continue;
            info.kind = TrackKind::Audio;
            info.sampleRate = static_cast<uint32_t>(rate);
            info.channels = static_cast<uint32_t>(channels);
        } else {
            continue;
        }
        info.codec = codecOf(info.codecName, bits, info.codecPrivate);
        t.stripped = std::move(done.stripped);
        const auto leaveOut = [&](const char* why) {
            info.codec = Codec::Other;
            into.trouble = "track " + std::to_string(info.id) + ' ' + why;
        };
        info.encrypted = done.encrypted;
        if (done.encrypted) leaveOut("is encrypted, which is not decoded here");
        else if (done.packed) leaveOut("is compressed as a whole, which is not undone here");
        into.tracks.push_back(std::move(t));
    }
}

void readWebmChapters(Element all, WebmHeader& into) {
    uint32_t id = 0;
    Element edition, atom, e, d;
    while (all.next(id, edition)) {
        if (id != mkv::kEdition) continue;
        while (edition.next(id, atom) && into.remarks.chapters.size() < kMostRemarks) {
            if (id != mkv::kAtom) continue;
            MediaChapter c;
            const auto time = [](const Element& v) { return static_cast<TimeNs>(std::min<uint64_t>(v.number(), uint64_t(1) << 62)); };
            while (atom.next(id, e)) {
                if (id == mkv::kChapterStart) c.start = time(e);
                else if (id == mkv::kChapterEnd) c.end = time(e);
                else if (id == mkv::kChapterDisplay && c.title.empty())
                    while (e.next(id, d))
                        if (id == mkv::kChapterText) c.title = d.text();
            }
            into.remarks.chapters.push_back(std::move(c));
        }
        if (!into.remarks.chapters.empty()) return;   // other editions order the same file otherwise
    }
}

void readWebmTags(Element all, WebmHeader& into) {
    uint32_t id = 0;
    Element tag, e, v;
    while (all.next(id, tag)) {
        if (id != mkv::kTag) continue;
        std::vector<std::pair<std::string, std::string>> found;
        bool ofTrack = false;
        while (tag.next(id, e)) {
            if (id == mkv::kTargets) {
                while (e.next(id, v))
                    if (id == mkv::kTagTrack && v.number()) ofTrack = true;
            } else if (id == mkv::kSimpleTag) {
                std::string name, text;
                while (e.next(id, v)) {
                    if (id == mkv::kTagName) name = v.text();
                    else if (id == mkv::kTagString) text = v.text();
                }
                if (!name.empty() && !text.empty()) found.emplace_back(std::move(name), std::move(text));
            }
        }
        if (ofTrack) continue;
        for (auto& f : found)
            if (into.remarks.tags.size() < kMostRemarks) into.remarks.tags.push_back(std::move(f));
    }
}

TimeNs opusDuration(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    const int config = data[0] >> 3, code = data[0] & 3;
    int64_t us = 0;
    if (config < 12) us = std::array<int, 4>{10000, 20000, 40000, 60000}[config & 3];
    else if (config < 16) us = config & 1 ? 20000 : 10000;
    else us = 2500 << (config & 3);
    const int frames = code == 0 ? 1 : code < 3 ? 2 : size > 1 ? data[1] & 63 : 0;
    return std::min<int64_t>(us * frames, 120000) * 1000;
}

namespace {

/// A lace's own number: an EBML size whose bits are the value.
bool laceNumber(Element& in, uint64_t& value, int& bytes) {
    if (!in.left()) return false;
    const uint8_t first = *in.data();
    bytes = std::countl_zero(first) + 1;
    if (bytes > 8 || in.left() < static_cast<size_t>(bytes)) return false;
    value = first & (0xffu >> bytes);
    for (int i = 1; i < bytes; ++i) value = value << 8 | in.data()[i];
    in.skip(static_cast<size_t>(bytes));
    return true;
}

/// The sizes of a block's frames, `in` being left at the first of them.
bool frameSizes(Element& in, int lacing, std::vector<size_t>& sizes) {
    sizes.clear();
    if (lacing == 0) {
        sizes.push_back(in.left());
        return true;
    }
    if (!in.left()) return false;
    const size_t count = size_t{*in.data()} + 1;
    in.skip(1);
    if (lacing == 2) {
        if (in.left() % count) return false;
        sizes.assign(count, in.left() / count);
        return true;
    }
    uint64_t sum = 0;
    int64_t last = 0;
    for (size_t i = 0; i + 1 < count; ++i) {
        int64_t size = 0;
        if (lacing == 1) {
            uint8_t b = 255;
            while (b == 255) {
                if (!in.left()) return false;
                b = *in.data();
                size += b;
                in.skip(1);
            }
        } else {
            uint64_t v = 0;
            int bytes = 0;
            if (!laceNumber(in, v, bytes) || v > (uint64_t(1) << 40)) return false;
            // The first is a size, the others how much more or less than the one before.
            size = static_cast<int64_t>(v);
            if (i) size = last + size - ((int64_t(1) << (7 * bytes - 1)) - 1);
            last = size;
        }
        if (size < 0 || static_cast<uint64_t>(size) > in.left()) return false;
        sum += static_cast<uint64_t>(size);
        sizes.push_back(static_cast<size_t>(size));
    }
    if (sum > in.left()) return false;
    sizes.push_back(in.left() - static_cast<size_t>(sum));
    return true;
}

} // namespace

bool readWebmBlock(Element body, bool group, int64_t clusterTicks, const WebmHeader& header, std::deque<MediaPacket>& out) {
    Element block = body;
    int64_t lasts = -1;
    TimeNs discard = 0;
    bool refers = false;
    Element alpha;
    if (group) {
        block = Element();
        uint32_t id = 0;
        Element e, more, v;
        while (body.next(id, e)) {
            if (id == mkv::kBlock) block = e;
            else if (id == mkv::kBlockDuration) lasts = static_cast<int64_t>(std::min<uint64_t>(e.number(), uint64_t(1) << 40));
            else if (id == mkv::kReference) refers = true;
            else if (id == mkv::kDiscard) discard = std::clamp<int64_t>(e.signedNumber(), 0, 10'000'000'000);
            else if (id == mkv::kAdditions) {
                while (e.next(id, more)) {
                    if (id != mkv::kMore) continue;
                    uint64_t which = 1;
                    Element bytes;
                    while (more.next(id, v)) {
                        if (id == mkv::kAddId) which = v.number();
                        else if (id == mkv::kAdditional) bytes = v;
                    }
                    if (which == 1) alpha = bytes;
                }
            }
        }
        if (!block.left()) return true;
    }

    uint64_t number = 0;
    int bytes = 0;
    if (!laceNumber(block, number, bytes) || block.left() < 3) return false;
    const uint8_t* p = block.data();
    const int64_t ticks = clusterTicks + static_cast<int16_t>(p[0] << 8 | p[1]);
    const uint8_t flags = p[2];
    block.skip(3);
    const WebmTrack* track = header.track(number);
    if (!track) return true;
    TimeNs at = 0, whole = 0;
    if (!header.time(ticks, at)) return false;
    at -= track->delay;
    if (lasts > 0) header.time(lasts, whole);

    std::vector<size_t> sizes;
    if (!frameSizes(block, flags >> 1 & 3, sizes)) return false;
    const bool sound = track->info.kind == TrackKind::Audio;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const size_t n = sizes[i];
        if (n > kMostFrame) return false;
        MediaPacket pkt;
        pkt.trackId = track->info.id;
        pkt.codec = track->info.codec;
        pkt.kind = track->info.kind;
        pkt.keyframe = sound || (group ? !refers : (flags & 0x80) != 0);
        pkt.pts = pkt.dts = at;
        pkt.data = std::make_shared<std::vector<uint8_t>>();
        pkt.data->reserve(track->stripped.size() + n);
        pkt.data->insert(pkt.data->end(), track->stripped.begin(), track->stripped.end());
        pkt.data->insert(pkt.data->end(), block.data(), block.data() + n);
        block.skip(n);
        if (whole > 0) pkt.duration = whole / static_cast<TimeNs>(sizes.size());
        else if (track->frameDuration > 0) pkt.duration = track->frameDuration;
        else if (track->info.codec == Codec::Opus) pkt.duration = opusDuration(pkt.data->data(), pkt.data->size());
        if (i + 1 == sizes.size()) {
            pkt.discard = discard;
            if (alpha.left()) pkt.alpha = std::make_shared<std::vector<uint8_t>>(alpha.bytes());
        }
        at += pkt.duration;
        out.push_back(std::move(pkt));
    }
    return true;
}

} // namespace bro::video
