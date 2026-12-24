#include "video/mp4_demuxer.h"

#include "video/audio_decoder.h"

#include <broaudio/codec/aac_decoder.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>

namespace bro::video {

namespace {

constexpr uint32_t fourcc(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]);
}

constexpr uint64_t kMostHeader = 512ull * 1024 * 1024;   // a moov of ten hours is some tens of MB
constexpr uint32_t kMostSample = 256u * 1024 * 1024;
constexpr uint32_t kPcmRun = 4096;   // frames
// How long before a seek's target sound begins. Opus asks for 80 ms; HE-AAC's
// numbers count from earlier ones, and are given whole a few times a second.
constexpr TimeNs kAudioLead = 500'000'000;

/// Units of `scale` a second as ns, without passing 64 bits on the way.
TimeNs toNs(int64_t v, uint32_t scale) {
    if (scale == 0) return 0;
    const int64_t s = v / scale, rest = v % scale;
    constexpr int64_t kMost = std::numeric_limits<int64_t>::max() / 1'000'000'000 - 1;
    return std::clamp(s, -kMost, kMost) * 1'000'000'000 + rest * 1'000'000'000 / scale;
}

std::FILE* openFile(const std::string& path) {
#ifdef _WIN32
    return _wfopen(std::filesystem::path(reinterpret_cast<const char8_t*>(path.c_str())).c_str(), L"rb");
#else
    return std::fopen(path.c_str(), "rb");
#endif
}

} // namespace

/// Bytes of a box, read from the front. Past the end it reads nothing but
/// zeros and is no longer `ok`.
class Mp4Demuxer::Boxes {
public:
    Boxes() = default;
    Boxes(const uint8_t* p, size_t n) : p_(p), end_(p + n) {}

    size_t left() const { return static_cast<size_t>(end_ - p_); }
    bool ok() const { return ok_; }
    const uint8_t* data() const { return p_; }
    std::vector<uint8_t> rest() const { return {p_, end_}; }

    uint64_t bits(int bytes) {
        if (left() < static_cast<size_t>(bytes)) {
            ok_ = false;
            p_ = end_;
            return 0;
        }
        uint64_t v = 0;
        for (int i = 0; i < bytes; ++i) v = v << 8 | *p_++;
        return v;
    }
    uint8_t u8() { return static_cast<uint8_t>(bits(1)); }
    uint16_t u16() { return static_cast<uint16_t>(bits(2)); }
    uint32_t u32() { return static_cast<uint32_t>(bits(4)); }
    int32_t i32() { return static_cast<int32_t>(bits(4)); }
    uint64_t u64() { return bits(8); }
    void skip(size_t n) {
        if (left() < n) {
            ok_ = false;
            p_ = end_;
        } else {
            p_ += n;
        }
    }
    Boxes take(size_t n) {
        const uint8_t* at = p_;
        skip(n);
        return ok_ ? Boxes(at, n) : Boxes();
    }

    /// The next box within these bytes. A size past the end is cut to it.
    bool next(uint32_t& type, Boxes& body) {
        if (left() < 8) return false;
        const uint8_t* start = p_;
        const size_t have = left();
        uint64_t size = u32();
        type = u32();
        if (size == 1) size = u64();
        else if (size == 0) size = have;
        const size_t head = static_cast<size_t>(p_ - start);
        if (!ok_ || size < head) return false;
        body = take(static_cast<size_t>(std::min<uint64_t>(size, have)) - head);
        return true;
    }
    /// The first box of that type.
    Boxes find(uint32_t wanted) const {
        Boxes in = *this, body;
        uint32_t type = 0;
        while (in.next(type, body))
            if (type == wanted) return body;
        return {};
    }

private:
    const uint8_t* p_ = nullptr;
    const uint8_t* end_ = nullptr;
    bool ok_ = true;
};

struct Mp4Demuxer::Box {
    uint32_t type = 0;
    uint64_t at = 0;      // the box itself
    uint64_t body = 0;    // its first byte after the header
    uint64_t end = 0;
};

TimeNs Mp4Demuxer::Track::at(const Sample& s) const {
    return toNs(s.dts + s.shown - editStart, timescale) + waitNs;
}
TimeNs Mp4Demuxer::Track::decodedAt(const Sample& s) const { return toNs(s.dts - editStart, timescale) + waitNs; }

// ── The file ────────────────────────────────────────────────────────────────

bool Mp4Demuxer::read(uint64_t at, void* into, size_t n) {
    if (at > size_ || n > size_ - at) return false;
#ifdef _WIN32
    if (_fseeki64(file_.get(), static_cast<__int64>(at), SEEK_SET) != 0) return false;
#else
    if (fseeko(file_.get(), static_cast<off_t>(at), SEEK_SET) != 0) return false;
#endif
    return std::fread(into, 1, n, file_.get()) == n;
}

bool Mp4Demuxer::topBox(uint64_t at, Box& box) {
    uint8_t head[16];
    if (!read(at, head, 8)) return false;
    Boxes b(head, 8);
    uint64_t size = b.u32();
    box.type = b.u32();
    box.at = at;
    box.body = at + 8;
    if (size == 1) {
        if (!read(at + 8, head, 8)) return false;
        size = Boxes(head, 8).u64();
        box.body += 8;
    } else if (size == 0) {
        size = size_ - at;
    }
    if (size < box.body - at) return false;
    box.end = size > size_ - at ? size_ : at + size;   // a recording cut short
    return true;
}

bool Mp4Demuxer::readBox(const Box& box, std::vector<uint8_t>& into) {
    if (box.end < box.body || box.end - box.body > kMostHeader) return false;
    into.resize(static_cast<size_t>(box.end - box.body));
    return into.empty() || read(box.body, into.data(), into.size());
}

bool Mp4Demuxer::open(const std::string& path) {
    file_.reset(openFile(path));
    size_ = 0;
    tracks_.clear();
    infos_.clear();
    lastError_.clear();
    if (!file_) return false;
    std::error_code ec;
#ifdef _WIN32
    const auto size = std::filesystem::file_size(std::filesystem::path(reinterpret_cast<const char8_t*>(path.c_str())), ec);
#else
    const auto size = std::filesystem::file_size(path, ec);
#endif
    if (ec) return false;
    size_ = size;

    Box box;
    if (!topBox(0, box)) return false;
    switch (box.type) {
        case fourcc("ftyp"): case fourcc("styp"): case fourcc("moov"): case fourcc("mdat"):
        case fourcc("free"): case fourcc("skip"): case fourcc("wide"): case fourcc("pnot"): break;
        default: return false;
    }

    std::vector<uint8_t> bytes;
    bool haveMovie = false;
    for (uint64_t at = 0; at < size_ && topBox(at, box); at = box.end) {
        if (box.type == fourcc("moov") && !haveMovie) {
            if (!readBox(box, bytes) || !movie(bytes)) {
                if (lastError_.empty()) lastError_ = "its movie header cannot be read";
                return false;
            }
            haveMovie = true;
        } else if (box.type == fourcc("moof") && haveMovie) {
            if (readBox(box, bytes)) fragment(bytes, box.at);
        }
    }
    if (!haveMovie) {
        lastError_ = "it has no movie header (moov): its recording was not finished";
        return false;
    }
    finish();
    if (infos_.empty()) lastError_ = "it has no picture or sound";
    return !infos_.empty();
}

// ── The movie header ────────────────────────────────────────────────────────

bool Mp4Demuxer::movie(const std::vector<uint8_t>& moov) {
    const Boxes all(moov.data(), moov.size());
    if (all.find(fourcc("cmov")).left()) {
        lastError_ = "its movie header is compressed (cmov)";
        return false;
    }
    Boxes mvhd = all.find(fourcc("mvhd"));
    const int version = mvhd.u8();
    mvhd.skip(3 + (version == 1 ? 16 : 8));
    const uint32_t scale = mvhd.u32();
    mvhd.skip((version == 1 ? 8 : 4) + 16);
    int32_t matrix[9];
    for (int32_t& m : matrix) m = mvhd.i32();
    if (!mvhd.ok() || scale == 0) return false;

    Boxes in = all, body;
    uint32_t type = 0;
    while (in.next(type, body))
        if (type == fourcc("trak")) track(body, matrix, scale);

    padding(all.find(fourcc("udta")).find(fourcc("meta")));
    Boxes mvex = all.find(fourcc("mvex"));
    while (mvex.next(type, body)) {
        if (type != fourcc("trex")) continue;
        body.skip(4);
        const uint32_t id = body.u32();
        body.skip(4);
        for (Track& t : tracks_) {
            if (t.info.id != id) continue;
            t.fragDuration = body.u32();
            t.fragSize = body.u32();
            t.fragFlags = body.u32();
        }
    }
    return true;
}

namespace {

/// How far a tkhd matrix turns the picture clockwise, y pointing down: a
/// quarter turn or none. Anything else, a mirror among them, is 0.
int turnOf(const int32_t* track, const int32_t* movie) {
    double m[4];   // x' = m0 x + m2 y, y' = m1 x + m3 y; the track's first, then the movie's
    const auto f = [](int32_t v) { return v / 65536.0; };
    m[0] = f(track[0]) * f(movie[0]) + f(track[1]) * f(movie[3]);
    m[1] = f(track[0]) * f(movie[1]) + f(track[1]) * f(movie[4]);
    m[2] = f(track[3]) * f(movie[0]) + f(track[4]) * f(movie[3]);
    m[3] = f(track[3]) * f(movie[1]) + f(track[4]) * f(movie[4]);
    const double most = std::max({std::fabs(m[0]), std::fabs(m[1]), std::fabs(m[2]), std::fabs(m[3])});
    if (most <= 0) return 0;
    const auto sign = [&](double v) { return std::fabs(v) < 0.01 * most ? 0 : v < 0 ? -1 : 1; };
    const int a = sign(m[0]), b = sign(m[1]), c = sign(m[2]), d = sign(m[3]);
    if (a == 0 && d == 0 && b == 1 && c == -1) return 90;
    if (a == -1 && d == -1 && b == 0 && c == 0) return 180;
    if (a == 0 && d == 0 && b == -1 && c == 1) return 270;
    return 0;
}

} // namespace

void Mp4Demuxer::track(Boxes trak, const int32_t* movieMatrix, uint32_t movieScale) {
    Track t;
    Boxes tkhd = trak.find(fourcc("tkhd"));
    int version = tkhd.u8();
    tkhd.skip(3 + (version == 1 ? 16 : 8));
    t.info.id = tkhd.u32();
    tkhd.skip(4 + (version == 1 ? 8 : 4) + 16);
    int32_t matrix[9];
    for (int32_t& m : matrix) m = tkhd.i32();
    if (!tkhd.ok()) return;

    const Boxes mdia = trak.find(fourcc("mdia"));
    Boxes hdlr = mdia.find(fourcc("hdlr"));
    hdlr.skip(8);
    const uint32_t handler = hdlr.u32();
    if (handler == fourcc("vide")) t.info.kind = TrackKind::Video;
    else if (handler == fourcc("soun")) t.info.kind = TrackKind::Audio;
    else return;

    Boxes mdhd = mdia.find(fourcc("mdhd"));
    version = mdhd.u8();
    mdhd.skip(3 + (version == 1 ? 16 : 8));
    t.timescale = mdhd.u32();
    const uint64_t length = version == 1 ? mdhd.u64() : mdhd.u32();
    if (!mdhd.ok() || t.timescale == 0) return;
    // All ones is how "not known" is written.
    if (length != (version == 1 ? ~0ull : 0xffffffffull) && length <= uint64_t(std::numeric_limits<int64_t>::max()))
        t.mediaDuration = static_cast<int64_t>(length);

    if (t.info.kind == TrackKind::Video) t.info.rotationDegrees = turnOf(matrix, movieMatrix);

    const Boxes stbl = mdia.find(fourcc("minf")).find(fourcc("stbl"));
    sampleEntry(stbl.find(fourcc("stsd")), t);
    if (t.info.kind == TrackKind::Video && (t.info.width == 0 || t.info.height == 0)) return;
    if (t.info.kind == TrackKind::Audio && (t.info.sampleRate == 0 || t.info.channels == 0)) return;
    if (!sampleTables(stbl, t)) {
        lastError_ = "track " + std::to_string(t.info.id) + " is left out: its sample tables do not agree with one another";
        return;
    }
    editList(trak.find(fourcc("edts")).find(fourcc("elst")), movieScale, t);
    tracks_.push_back(std::move(t));
}

void Mp4Demuxer::editList(Boxes elst, uint32_t movieScale, Track& t) {
    if (elst.left() < 8) return;
    const int version = elst.u8();
    elst.skip(3);
    const uint32_t count = elst.u32();
    bool found = false;
    for (uint32_t i = 0; i < count && elst.left(); ++i) {
        const uint64_t length = version == 1 ? elst.u64() : elst.u32();
        const int64_t from = version == 1 ? static_cast<int64_t>(elst.u64()) : elst.i32();
        elst.skip(4);   // its rate
        if (!elst.ok() || length > uint64_t(std::numeric_limits<int64_t>::max())) return;
        if (from < 0) {
            if (!found) t.waitNs += toNs(static_cast<int64_t>(length), movieScale);
        } else if (!found) {
            t.editStart = from;
            t.editDurationNs = toNs(static_cast<int64_t>(length), movieScale);
            found = true;
        } else {
            lastError_ = "track " + std::to_string(t.info.id) + " is cut together from several runs; only the first is played";
            return;
        }
    }
}

/// Whether its AAC has band replication, which a stream may say in its packets
/// alone.
bool Mp4Demuxer::replicated(const Track& t) {
    if (t.info.codec != Codec::AAC || t.samples.empty() || t.samples[0].size > 1u << 20) return false;
    const auto decoder = broaudio::AacDecoder::create(t.info.codecPrivate.data(), t.info.codecPrivate.size());
    std::vector<uint8_t> packet(t.samples[0].size);
    std::vector<float> sound;
    return decoder && read(t.samples[0].offset, packet.data(), packet.size()) && decoder->decode(packet.data(), packet.size(), sound) &&
           sound.size() > 1024 * static_cast<size_t>(decoder->channels());
}

/// iTunes and Apple's encoders write no edit list, but a remark of the frames
/// put before and after the sound: iTunSMPB, in hex, at
/// the core's rate. What they leave out is that band replication comes 481
/// samples after its core.
void Mp4Demuxer::padding(Boxes meta) {
    meta.skip(4);
    Boxes list = meta.find(fourcc("ilst")), item;
    uint32_t type = 0;
    while (list.next(type, item)) {
        if (type != fourcc("----")) continue;
        const std::vector<uint8_t> name = item.find(fourcc("name")).rest(), data = item.find(fourcc("data")).rest();
        if (name.size() != 12 || std::memcmp(name.data() + 4, "iTunSMPB", 8) != 0 || data.size() < 8) continue;
        const std::string text(data.begin() + 8, data.end());
        unsigned long long before = 0, after = 0, sound = 0;
        if (std::sscanf(text.c_str(), " %*8x %8llx %8llx %16llx", &before, &after, &sound) != 3 || !sound || sound >> 32) return;
        for (Track& t : tracks_) {
            if (t.info.kind != TrackKind::Audio || t.editStart || t.editDurationNs || t.mediaDuration <= 0) continue;
            const double unit = static_cast<double>(t.mediaDuration) / static_cast<double>(before + after + sound);
            t.editStart = std::llround(static_cast<double>(before + (replicated(t) ? 481 : 0)) * unit);
            t.editDurationNs = toNs(std::llround(static_cast<double>(sound) * unit), t.timescale);
        }
        return;
    }
}

// ── What the samples are ────────────────────────────────────────────────────

void Mp4Demuxer::sampleEntry(Boxes stsd, Track& t) {
    stsd.skip(8);
    Boxes entry;
    uint32_t type = 0;
    if (!stsd.next(type, entry)) return;
    entry.skip(8);   // six reserved, and which data reference
    if (t.info.kind == TrackKind::Audio) return soundEntry(entry, type, t);

    entry.skip(16);
    t.info.width = entry.u16();
    t.info.height = entry.u16();
    entry.skip(50);
    if (!entry.ok()) return;
    uint32_t config = 0;
    switch (type) {
        case fourcc("avc1"): case fourcc("avc3"): t.info.codec = Codec::H264; config = fourcc("avcC"); break;
        case fourcc("hvc1"): case fourcc("hev1"):
        case fourcc("dvh1"): case fourcc("dvhe"): t.info.codec = Codec::H265; config = fourcc("hvcC"); break;
        case fourcc("av01"): t.info.codec = Codec::AV1; config = fourcc("av1C"); break;
        case fourcc("vp09"): t.info.codec = Codec::VP9; config = fourcc("vpcC"); break;
        case fourcc("vp08"): t.info.codec = Codec::VP8; config = fourcc("vpcC"); break;
        case fourcc("mp4v"): t.info.codec = Codec::MPEG4; break;
        case fourcc("apch"): case fourcc("apcn"): case fourcc("apcs"): case fourcc("apco"):
        case fourcc("ap4h"): case fourcc("ap4x"): t.info.codec = Codec::ProRes; break;
        default: t.info.codec = Codec::Other; break;
    }
    if (config) t.info.codecPrivate = entry.find(config).rest();
    Boxes in = entry, colr;
    while (in.next(type, colr)) {
        if (type != fourcc("colr")) continue;   // there may be two: an ICC profile beside this
        const uint32_t kind = colr.u32();
        if (kind != fourcc("nclx") && kind != fourcc("nclc")) continue;
        PictureColour& c = t.info.colour;
        c.primaries = static_cast<uint8_t>(colr.u16());
        c.transfer = static_cast<uint8_t>(colr.u16());
        c.matrix = static_cast<uint8_t>(colr.u16());
        c.fullRange = kind == fourcc("nclx") && (colr.u8() & 0x80);
        if (!colr.ok()) c = {};
    }
}

namespace {

/// The length of an MPEG-4 descriptor: seven bits a byte.
template <class Bytes>
size_t descriptorLength(Bytes& in) {
    size_t n = 0;
    for (int i = 0; i < 4; ++i) {
        const uint8_t b = in.u8();
        n = n << 7 | (b & 0x7f);
        if (!(b & 0x80)) break;
    }
    return std::min(n, in.left());
}

} // namespace

void Mp4Demuxer::soundEntry(Boxes entry, uint32_t type, Track& t) {
    const int version = entry.u16();   // QuickTime's; 0 everywhere else
    entry.skip(6);
    t.info.channels = entry.u16();
    PcmFormat pcm;
    pcm.bits = static_cast<uint8_t>(entry.u16());
    entry.skip(4);
    t.info.sampleRate = entry.u32() >> 16;
    if (version == 1) {
        entry.skip(16);
    } else if (version == 2) {
        entry.skip(4);
        const uint64_t bits = entry.u64();
        double rate = 0;
        std::memcpy(&rate, &bits, 8);
        t.info.sampleRate = rate > 0 && rate < 1e6 ? static_cast<uint32_t>(std::lround(rate)) : 0;
        t.info.channels = entry.u32();
        entry.skip(4);
        pcm.bits = static_cast<uint8_t>(entry.u32());
        const uint32_t flags = entry.u32();
        pcm.floats = flags & 1;
        pcm.bigEndian = flags & 2;
        pcm.offset = !(flags & 5);
        entry.skip(8);
    }
    if (!entry.ok() || t.info.channels > 64) {
        t.info.channels = 0;
        return;
    }
    // A rate past 16 bits does not fit there, and the media's own clock is it.
    if (t.info.sampleRate == 0) t.info.sampleRate = t.timescale;

    switch (type) {
        case fourcc("mp4a"): {
            Boxes esds = entry.find(fourcc("esds"));
            if (!esds.left()) esds = entry.find(fourcc("wave")).find(fourcc("esds"));
            t.info.codec = Codec::AAC;
            esds.skip(4);
            if (esds.u8() != 3) break;
            descriptorLength(esds);
            esds.skip(2);
            const uint8_t flags = esds.u8();
            if (flags & 0x80) esds.skip(2);
            if (flags & 0x40) esds.skip(esds.u8());
            if (flags & 0x20) esds.skip(2);
            if (esds.u8() != 4) break;
            descriptorLength(esds);
            const uint8_t object = esds.u8();
            if (object == 0x69 || object == 0x6b) t.info.codec = Codec::MP3;
            else if (object != 0x40 && (object < 0x66 || object > 0x68)) t.info.codec = Codec::Other;
            esds.skip(12);
            if (esds.u8() != 5) break;
            const size_t n = descriptorLength(esds);
            t.info.codecPrivate = esds.take(n).rest();
            break;
        }
        case fourcc("Opus"): {
            t.info.codec = Codec::Opus;
            t.info.sampleRate = 48000;
            // dOps is an OpusHead with its numbers the other way round.
            Boxes d = entry.find(fourcc("dOps"));
            std::vector<uint8_t> v = d.rest();
            if (v.size() < 11) break;
            v[0] = 1;
            std::swap(v[2], v[3]);
            std::swap(v[4], v[7]);
            std::swap(v[5], v[6]);
            std::swap(v[8], v[9]);
            t.info.channels = v[1];
            static constexpr char kHead[] = "OpusHead";
            v.insert(v.begin(), kHead, kHead + 8);
            t.info.codecPrivate = std::move(v);
            break;
        }
        case fourcc("fLaC"): t.info.codec = Codec::FLAC; t.info.codecPrivate = entry.find(fourcc("dfLa")).rest(); break;
        case fourcc(".mp3"): t.info.codec = Codec::MP3; break;
        case fourcc("ac-3"): t.info.codec = Codec::AC3; break;
        case fourcc("ec-3"): t.info.codec = Codec::EAC3; break;
        case fourcc("sowt"): case fourcc("twos"): case fourcc("lpcm"): case fourcc("in24"): case fourcc("in32"):
        case fourcc("fl32"): case fourcc("fl64"): case fourcc("raw "): case fourcc("ipcm"): case fourcc("fpcm"): {
            t.info.codec = Codec::PCM;
            Boxes enda = entry.find(fourcc("wave")).find(fourcc("enda"));
            const bool little = enda.left() >= 2 && enda.u16() == 1;
            switch (type) {
                case fourcc("sowt"): break;
                case fourcc("twos"): pcm.bigEndian = true; break;
                case fourcc("raw "): pcm.offset = true; pcm.bigEndian = true; break;
                case fourcc("in24"): pcm.bits = 24; pcm.bigEndian = !little; break;
                case fourcc("in32"): pcm.bits = 32; pcm.bigEndian = !little; break;
                case fourcc("fl32"): pcm.bits = 32; pcm.floats = true; pcm.bigEndian = !little; break;
                case fourcc("fl64"): pcm.bits = 64; pcm.floats = true; pcm.bigEndian = !little; break;
                case fourcc("lpcm"): if (version != 2) pcm.bigEndian = true; break;
                default: {
                    Boxes pcmC = entry.find(fourcc("pcmC"));
                    pcmC.skip(4);
                    pcm.bigEndian = !(pcmC.u8() & 1);
                    pcm.bits = pcmC.u8();
                    pcm.floats = type == fourcc("fpcm");
                }
            }
            if (!pcm.valid()) {
                t.info.codec = Codec::Other;
                break;
            }
            t.frameBytes = t.info.channels * (pcm.bits / 8u);
            t.info.codecPrivate = pcm.bytes();
            break;
        }
        default: t.info.codec = Codec::Other; break;
    }
}

// ── Where the samples are ───────────────────────────────────────────────────

bool Mp4Demuxer::sampleTables(Boxes stbl, Track& t) {
    Boxes stsz = stbl.find(fourcc("stsz"));
    int compact = 0;
    uint32_t each = 0;
    if (stsz.left()) {
        stsz.skip(4);
        each = stsz.u32();
    } else {
        stsz = stbl.find(fourcc("stz2"));
        stsz.skip(7);
        compact = stsz.left() ? stsz.u8() : 0;
        if (compact != 0 && compact != 4 && compact != 8 && compact != 16) return false;
    }
    const uint32_t count = stsz.left() ? stsz.u32() : 0;
    if (count == 0) return true;   // all of it is in fragments
    if (t.frameBytes) return pcmRuns(stbl, count, t);
    // No more samples than there are sizes for, or than fit in the file.
    if (each ? uint64_t(count) * each > size_ : uint64_t(count) * uint64_t(compact ? compact : 32) > uint64_t(stsz.left()) * 8 + 7)
        return false;

    std::vector<Sample>& samples = t.samples;
    samples.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t n = each;
        if (!each) {
            if (compact == 4) {
                n = i % 2 ? *(stsz.data() - 1) & 15 : stsz.u8() >> 4;
            } else {
                n = compact == 8 ? stsz.u8() : compact == 16 ? stsz.u16() : stsz.u32();
            }
        }
        samples[i].size = n;
    }

    // Their places: chunks, and how many samples each has.
    Boxes stco = stbl.find(fourcc("stco"));
    const bool wide = !stco.left();
    if (wide) stco = stbl.find(fourcc("co64"));
    stco.skip(4);
    const uint32_t chunks = stco.u32();
    if (uint64_t(chunks) * (wide ? 8 : 4) > stco.left()) return false;
    Boxes stsc = stbl.find(fourcc("stsc"));
    stsc.skip(4);
    const uint32_t runs = stsc.u32();
    if (runs == 0 || uint64_t(runs) * 12 > stsc.left()) return false;
    uint32_t runFirst = stsc.u32(), perChunk = stsc.u32();
    stsc.skip(4);
    uint32_t runsLeft = runs - 1, nextFirst = runsLeft ? stsc.u32() : 0;
    if (runFirst != 1) return false;
    size_t at = 0;
    for (uint32_t c = 1; c <= chunks && at < samples.size(); ++c) {
        if (runsLeft && c == nextFirst) {
            perChunk = stsc.u32();
            stsc.skip(4);
            nextFirst = --runsLeft ? stsc.u32() : 0;
        }
        uint64_t offset = wide ? stco.u64() : stco.u32();
        for (uint32_t k = 0; k < perChunk && at < samples.size(); ++k, ++at) {
            samples[at].offset = offset;
            offset += samples[at].size;
        }
    }
    samples.resize(at);   // sizes with no chunk to be in

    // Their times.
    Boxes stts = stbl.find(fourcc("stts"));
    stts.skip(4);
    uint32_t left = stts.u32();
    int64_t dts = 0;
    for (size_t i = 0; left && i < samples.size() && stts.left() >= 8; --left) {
        uint32_t n = stts.u32();
        const int32_t delta = stts.i32();   // some writers put a small negative one here
        for (; n && i < samples.size(); --n, ++i) {
            samples[i].dts = dts;
            samples[i].duration = delta > 0 ? static_cast<uint32_t>(delta) : 0;
            dts += delta > 0 ? delta : 0;
        }
    }
    t.fragEnd = dts;
    Boxes ctts = stbl.find(fourcc("ctts"));
    ctts.skip(4);
    left = ctts.left() ? ctts.u32() : 0;
    for (size_t i = 0; left && i < samples.size() && ctts.left() >= 8; --left) {
        uint32_t n = ctts.u32();
        const int32_t shown = ctts.i32();   // signed in version 1, and never past 2^31 in version 0
        for (; n && i < samples.size(); --n, ++i) samples[i].shown = shown;
    }

    // Which can be started from: all, where the table is not there.
    Boxes stss = stbl.find(fourcc("stss"));
    if (stss.left()) {
        for (Sample& s : samples) s.key = false;
        stss.skip(4);
        for (left = stss.u32(); left && stss.left() >= 4; --left) {
            const uint32_t n = stss.u32();
            if (n >= 1 && n <= samples.size()) samples[n - 1].key = true;
        }
    }
    return true;
}

bool Mp4Demuxer::pcmRuns(Boxes stbl, uint32_t frames, Track& t) {
    Boxes stco = stbl.find(fourcc("stco"));
    const bool wide = !stco.left();
    if (wide) stco = stbl.find(fourcc("co64"));
    stco.skip(4);
    uint32_t chunks = stco.u32();
    Boxes stsc = stbl.find(fourcc("stsc")), stts = stbl.find(fourcc("stts"));
    stsc.skip(4);
    uint32_t runs = stsc.u32();
    if (runs == 0 || stsc.u32() != 1) return false;
    uint32_t perChunk = stsc.u32();
    stsc.skip(4);
    uint32_t nextFirst = --runs ? stsc.u32() : 0;
    stts.skip(12);
    const uint32_t delta = std::max(1u, stts.u32());   // PCM keeps one rate
    if (!stsc.ok() || !stts.ok() || uint64_t(chunks) * (wide ? 8 : 4) > stco.left()) return false;
    uint64_t done = 0;
    for (uint32_t c = 1; c <= chunks && done < frames; ++c) {
        if (runs && c == nextFirst) {
            perChunk = stsc.u32();
            stsc.skip(4);
            nextFirst = --runs ? stsc.u32() : 0;
        }
        uint64_t offset = wide ? stco.u64() : stco.u32();
        for (uint32_t left = static_cast<uint32_t>(std::min<uint64_t>(perChunk, frames - done)); left;) {
            const uint32_t n = std::min(left, kPcmRun);
            if (offset >= size_) return true;   // cut short
            Sample s;
            s.offset = offset;
            s.size = n * t.frameBytes;
            s.dts = static_cast<int64_t>(done) * delta;
            s.duration = n * delta;
            t.samples.push_back(s);
            offset += s.size;
            done += n;
            left -= n;
            t.fragEnd = static_cast<int64_t>(done) * delta;
        }
    }
    return true;
}

void Mp4Demuxer::fragment(const std::vector<uint8_t>& moof, uint64_t moofAt) {
    Boxes in(moof.data(), moof.size()), traf;
    uint32_t type = 0;
    uint64_t after = moofAt;   // where the last run's data ended
    while (in.next(type, traf)) {
        if (type != fourcc("traf")) continue;
        Boxes tfhd = traf.find(fourcc("tfhd"));
        const uint32_t flags = tfhd.u32() & 0xffffff, id = tfhd.u32();
        Track* t = nullptr;
        for (Track& one : tracks_)
            if (one.info.id == id) t = &one;
        if (!t || !tfhd.ok()) continue;
        uint64_t base = flags & 0x01 ? tfhd.u64() : flags & 0x020000 ? moofAt : after;
        if (flags & 0x02) tfhd.skip(4);
        const uint32_t duration = flags & 0x08 ? tfhd.u32() : t->fragDuration;
        const uint32_t size = flags & 0x10 ? tfhd.u32() : t->fragSize;
        const uint32_t how = flags & 0x20 ? tfhd.u32() : t->fragFlags;

        Boxes tfdt = traf.find(fourcc("tfdt"));
        if (tfdt.left()) {
            const int version = tfdt.u8();
            tfdt.skip(3);
            const uint64_t at = version == 1 ? tfdt.u64() : tfdt.u32();
            if (tfdt.ok() && at < uint64_t(1) << 62) t->fragEnd = static_cast<int64_t>(at);
        }

        Boxes runs = traf, trun;
        uint64_t data = base;
        while (runs.next(type, trun)) {
            if (type != fourcc("trun")) continue;
            const uint32_t has = trun.u32() & 0xffffff, count = trun.u32();
            if (has & 0x01) data = base + static_cast<uint64_t>(static_cast<int64_t>(trun.i32()));
            const uint32_t firstHow = has & 0x04 ? trun.u32() : how;
            const size_t each = 4u * ((has >> 8 & 1) + (has >> 9 & 1) + (has >> 10 & 1) + (has >> 11 & 1));
            // As many as are written out; where nothing is, as many as fit in the file.
            if (each ? count > trun.left() / each : size == 0 || count > size_ / size) break;
            t->samples.reserve(t->samples.size() + count);
            for (uint32_t i = 0; i < count; ++i) {
                Sample s;
                s.duration = has & 0x100 ? trun.u32() : duration;
                s.size = has & 0x200 ? trun.u32() : size;
                const uint32_t f = has & 0x400 ? trun.u32() : i == 0 ? firstHow : how;
                s.shown = has & 0x800 ? trun.i32() : 0;
                s.key = !(f & 0x10000);
                s.offset = data;
                s.dts = t->fragEnd;
                data += s.size;
                t->fragEnd += s.duration;
                if (t->frameBytes && !t->samples.empty()) {
                    Sample& last = t->samples.back();
                    if (last.offset + last.size == s.offset && last.dts + last.duration == s.dts &&
                        last.size + s.size <= kPcmRun * t->frameBytes) {
                        last.size += s.size;
                        last.duration += s.duration;
                        continue;
                    }
                }
                t->samples.push_back(s);
            }
        }
        after = data;
    }
}

void Mp4Demuxer::finish() {
    for (Track& t : tracks_) {
        // To where the last picture is done being shown. What the header says
        // is how long they all last together, which with pictures shown out of
        // order is less, and of fragments nothing.
        int64_t length = t.samples.empty() ? t.mediaDuration : 0;
        for (const Sample& s : t.samples) length = std::max(length, s.dts + s.shown + int64_t(s.duration));
        TimeNs whole = toNs(std::max<int64_t>(0, length - t.editStart), t.timescale);
        if (t.editDurationNs > 0) whole = std::min(whole, t.editDurationNs);
        t.info.durationNs = whole + t.waitNs;
        if (t.info.kind == TrackKind::Video && t.samples.size() > 1 && t.fragEnd > t.samples.front().dts)
            t.info.frameRate = static_cast<double>(t.samples.size()) * t.timescale / static_cast<double>(t.fragEnd - t.samples.front().dts);
        infos_.push_back(t.info);
    }
}

// ── Reading ─────────────────────────────────────────────────────────────────

void Mp4Demuxer::setActiveTracks(const std::vector<uint32_t>& trackIds) {
    for (Track& t : tracks_) t.active = std::find(trackIds.begin(), trackIds.end(), t.info.id) != trackIds.end();
}

bool Mp4Demuxer::readPacket(MediaPacket& out) {
    for (;;) {
        // The one that is wanted first, however the file has laid them out.
        Track* t = nullptr;
        for (Track& one : tracks_) {
            if (!one.active) continue;
            // Past the end of the edit nothing is shown, nor anything made from it.
            while (one.next < one.samples.size() && one.editDurationNs > 0 &&
                   one.decodedAt(one.samples[one.next]) >= one.waitNs + one.editDurationNs &&
                   one.at(one.samples[one.next]) >= one.waitNs + one.editDurationNs)
                one.next = one.samples.size();
            if (one.next == one.samples.size()) continue;
            if (!t || one.decodedAt(one.samples[one.next]) < t->decodedAt(t->samples[t->next])) t = &one;
        }
        if (!t) return false;
        const Sample& s = t->samples[t->next++];
        if (s.size == 0) continue;
        if (s.size > kMostSample || s.offset > size_ || s.size > size_ - s.offset) {
            // What was cut off the end; another track may still have some.
            lastError_ = "the file ends before its samples do";
            t->next = t->samples.size();
            continue;
        }
        auto bytes = std::make_shared<std::vector<uint8_t>>(s.size);
        if (!read(s.offset, bytes->data(), bytes->size())) {
            lastError_ = "a sample could not be read";
            return false;
        }
        out.trackId = t->info.id;
        out.codec = t->info.codec;
        out.kind = t->info.kind;
        out.keyframe = s.key;
        out.pts = t->at(s);
        out.duration = toNs(s.duration, t->timescale);
        out.data = std::move(bytes);
        return true;
    }
}

bool Mp4Demuxer::seekTo(TimeNs pts) {
    // Where a track must start for what is shown at `pts`.
    const auto start = [](const Track& t, TimeNs when) {
        size_t best = 0;
        for (size_t i = 0; i < t.samples.size(); ++i) {
            if (t.decodedAt(t.samples[i]) > when) break;
            if (t.samples[i].key && t.at(t.samples[i]) <= when) best = i;
        }
        return best;
    };
    TimeNs from = pts;
    const Track* leads = nullptr;
    for (Track& t : tracks_) {
        if (!t.active || leads || t.info.kind != TrackKind::Video || t.samples.empty()) continue;
        t.next = start(t, pts);
        from = std::min(pts, t.at(t.samples[t.next]));
        leads = &t;
    }
    bool any = leads != nullptr;
    for (Track& t : tracks_) {
        if (!t.active || &t == leads || t.samples.empty()) continue;
        t.next = start(t, t.info.kind == TrackKind::Audio ? from - kAudioLead : from);
        any = true;
    }
    return any;
}

} // namespace bro::video
