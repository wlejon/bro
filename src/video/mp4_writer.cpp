#include "video/mp4_writer.h"

#include "video/mp4_boxes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <utility>

namespace bro::video {

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kMovieScale = 90000, kPictureScale = 90000;
constexpr int64_t kLongestSound = 2'000'000'000;   // of a fragment without a picture track, ns
constexpr uint64_t kNarrow = 0xffffffffull;

void put(Bytes& out, uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void zeros(Bytes& out, size_t n) { out.insert(out.end(), n, uint8_t{0}); }
void append(Bytes& out, const Bytes& more) { out.insert(out.end(), more.begin(), more.end()); }

template <class Fill>
void box(Bytes& out, uint32_t type, Fill fill) {
    const size_t at = out.size();
    put(out, 0, 4);
    put(out, type, 4);
    fill();
    const uint64_t size = out.size() - at;
    for (int i = 0; i < 4; ++i) out[at + static_cast<size_t>(i)] = static_cast<uint8_t>(size >> (24 - 8 * i));
}
template <class Fill>
void fullBox(Bytes& out, uint32_t type, int version, uint32_t flags, Fill fill) {
    box(out, type, [&] {
        put(out, static_cast<uint32_t>(version) << 24 | flags, 4);
        fill();
    });
}

int64_t toScale(TimeNs ns, uint32_t scale) {
    const int64_t s = ns / 1'000'000'000, rest = ns % 1'000'000'000;
    return s * scale + std::llround(static_cast<double>(rest) * scale / 1e9);
}

uint8_t vp9Level(const TrackInfo& t) {
    struct Level {
        int name;
        double rate, size;
    };
    static constexpr Level kLevels[] = {
        {10, 829440, 36864}, {11, 2764800, 73728}, {20, 4608000, 122880}, {21, 9216000, 245760}, {30, 20736000, 552960},
        {31, 36864000, 983040}, {40, 83558400, 2228224}, {41, 160432128, 2228224}, {50, 311951360, 8912896},
        {51, 588251136, 8912896}, {52, 1176502272, 8912896}, {60, 1176502272, 35651584}, {61, 2353004544, 35651584},
    };
    const double size = static_cast<double>(t.width) * t.height, rate = size * (t.frameRate > 0 ? t.frameRate : 30);
    for (const Level& l : kLevels)
        if (size <= l.size && rate <= l.rate) return static_cast<uint8_t>(l.name);
    return 62;
}

/// VP8's and VP9's configuration, which their streams say in a key frame.
Bytes vpcBox(const WriterTrack& track, const Bytes& first) {
    const TrackInfo& t = track.info;
    int profile = 0, bits = 8, chroma = 1;
    if (t.codec == Codec::VP9 && first.size() > 4 && first[0] >> 6 == 2) {
        profile = (first[0] >> 5 & 1) | (first[0] >> 4 & 1) << 1;
        if (profile == 2) bits = first[4] & 0x80 ? 12 : 10;
        if (profile == 3) bits = first[4] & 0x40 ? 12 : 10;
        if (profile & 1) chroma = 3;
    }
    Bytes out;
    fullBox(out, fourcc("vpcC"), 1, 0, [&] {
        put(out, static_cast<uint64_t>(profile), 1);
        put(out, vp9Level(t), 1);
        put(out, static_cast<uint64_t>(bits << 4 | chroma << 1 | (t.colour.fullRange ? 1 : 0)), 1);
        put(out, t.colour.primaries, 1);
        put(out, t.colour.transfer, 1);
        put(out, t.colour.matrix, 1);
        put(out, 0, 2);
    });
    return out;
}

/// An OpusHead with its numbers the other way round.
Bytes opusBox(const TrackInfo& t) {
    Bytes h = t.codecPrivate;
    if (h.size() < 19) {
        h.assign(19, 0);
        h[9] = static_cast<uint8_t>(t.channels);
        h[12] = 0x80;   // 48000
        h[13] = 0xbb;
    }
    Bytes out;
    box(out, fourcc("dOps"), [&] {
        put(out, 0, 1);
        for (const int from : {9, 11, 10, 15, 14, 13, 12, 17, 16, 18}) out.push_back(h[static_cast<size_t>(from)]);
        out.insert(out.end(), h.begin() + 19, h.end());
    });
    return out;
}

void descriptor(Bytes& out, uint8_t tag, const Bytes& body) {
    out.push_back(tag);
    for (const int shift : {21, 14, 7, 0}) out.push_back(static_cast<uint8_t>((body.size() >> shift & 0x7f) | (shift ? 0x80 : 0)));
    append(out, body);
}

Bytes esdsBox(const TrackInfo& t) {
    Bytes decoder, stream, out;
    decoder.push_back(t.codec == Codec::MP3 ? 0x6b : 0x40);
    decoder.push_back(0x15);   // sound
    zeros(decoder, 3 + 4 + 4);
    if (!t.codecPrivate.empty() && t.codec == Codec::AAC) descriptor(decoder, 5, t.codecPrivate);
    zeros(stream, 3);
    descriptor(stream, 4, decoder);
    descriptor(stream, 6, Bytes{2});
    fullBox(out, fourcc("esds"), 0, 0, [&] { descriptor(out, 3, stream); });
    return out;
}

Bytes flacBox(const TrackInfo& t) {
    Bytes out;
    box(out, fourcc("dfLa"), [&] {
        const Bytes& p = t.codecPrivate;
        const bool native = p.size() > 4 && std::memcmp(p.data(), "fLaC", 4) == 0;
        if (native) zeros(out, 4);
        out.insert(out.end(), p.begin() + (native ? 4 : 0), p.end());
    });
    return out;
}

Bytes plainBox(uint32_t type, const Bytes& body) {
    Bytes out;
    box(out, type, [&] { append(out, body); });
    return out;
}

uint32_t entryOf(Codec codec) {
    switch (codec) {
        case Codec::VP8: return fourcc("vp08");
        case Codec::VP9: return fourcc("vp09");
        case Codec::AV1: return fourcc("av01");
        case Codec::H264: return fourcc("avc1");
        case Codec::H265: return fourcc("hvc1");
        case Codec::Opus: return fourcc("Opus");
        case Codec::FLAC: return fourcc("fLaC");
        case Codec::AAC: case Codec::MP3: return fourcc("mp4a");
        default: return 0;
    }
}

} // namespace

Mp4Writer::Mp4Writer(std::vector<WriterTrack> tracks, Mp4Layout layout) : MediaWriter(std::move(tracks)), layout_(layout) {
    for (const WriterTrack& t : tracks_) {
        Run r;
        r.scale = t.info.kind == TrackKind::Video ? kPictureScale : t.info.codec == Codec::Opus ? 48000 : std::max(1u, t.info.sampleRate);
        runs_.push_back(std::move(r));
        if (!entryOf(t.info.codec)) lastError_ = "MP4 is not written with this codec";
    }
}

void Mp4Writer::describe(size_t i, const Bytes& first) {
    const TrackInfo& t = tracks_[i].info;
    Bytes& c = runs_[i].config;
    if (!c.empty()) return;
    switch (t.codec) {
        case Codec::VP8: case Codec::VP9: c = vpcBox(tracks_[i], first); break;
        case Codec::AV1: c = plainBox(fourcc("av1C"), t.codecPrivate); break;
        case Codec::H264: c = plainBox(fourcc("avcC"), t.codecPrivate); break;
        case Codec::H265: c = plainBox(fourcc("hvcC"), t.codecPrivate); break;
        case Codec::Opus: c = opusBox(t); break;
        case Codec::FLAC: c = flacBox(t); break;
        case Codec::AAC: case Codec::MP3: c = esdsBox(t); break;
        default: break;
    }
}

// ── The header ──────────────────────────────────────────────────────────────

int64_t Mp4Writer::lasts(size_t track, size_t i) const {
    const Run& r = runs_[track];
    const Sample& s = r.samples[i];
    if (i + 1 < r.samples.size()) return std::max<int64_t>(0, r.samples[i + 1].dts - s.dts);
    if (s.lasts > 0) return s.lasts;
    if (tracks_[track].frameDuration > 0) return toScale(tracks_[track].frameDuration, r.scale);
    return r.step;
}

int64_t Mp4Writer::mediaLength(size_t track) const {
    const Run& r = runs_[track];
    return r.samples.empty() ? 0 : r.samples.back().dts + lasts(track, r.samples.size() - 1) - r.samples.front().dts;
}

void Mp4Writer::entryBox(Bytes& out, size_t i) const {
    const TrackInfo& t = tracks_[i].info;
    box(out, entryOf(t.codec), [&] {
        zeros(out, 6);
        put(out, 1, 2);   // which data reference
        if (t.kind == TrackKind::Audio) {
            zeros(out, 8);
            put(out, t.channels, 2);
            put(out, 16, 2);
            zeros(out, 4);
            const uint32_t rate = t.codec == Codec::Opus ? 48000 : t.sampleRate;
            put(out, rate <= 0xffff ? uint64_t{rate} << 16 : 0, 4);
            append(out, runs_[i].config);
            return;
        }
        zeros(out, 16);
        put(out, t.width, 2);
        put(out, t.height, 2);
        put(out, 0x00480000, 4);   // 72 dots an inch
        put(out, 0x00480000, 4);
        zeros(out, 4);
        put(out, 1, 2);
        zeros(out, 32);
        put(out, 24, 2);
        put(out, 0xffff, 2);
        append(out, runs_[i].config);
        box(out, fourcc("colr"), [&] {
            put(out, fourcc("nclx"), 4);
            put(out, t.colour.primaries, 2);
            put(out, t.colour.transfer, 2);
            put(out, t.colour.matrix, 2);
            put(out, t.colour.fullRange ? 0x80 : 0, 1);
        });
        const HdrGrade& g = t.hdr;
        if (g.mastering())
            box(out, fourcc("mdcv"), [&] {
                for (const float* at : {g.green, g.blue, g.red, g.white})
                    for (int k = 0; k < 2; ++k) put(out, static_cast<uint64_t>(std::llround(std::clamp(at[k], 0.0f, 1.0f) * 50000.0)), 2);
                put(out, static_cast<uint64_t>(std::llround(std::clamp(g.maxLuminance, 0.0f, 400000.0f) * 10000.0)), 4);
                put(out, static_cast<uint64_t>(std::llround(std::clamp(g.minLuminance, 0.0f, 400000.0f) * 10000.0)), 4);
            });
        if (g.light())
            box(out, fourcc("clli"), [&] {
                put(out, std::min(g.maxContentLight, 65535u), 2);
                put(out, std::min(g.maxAverageLight, 65535u), 2);
            });
    });
}

/// Where the samples are, when, and how large. A fragmented file's are empty.
void Mp4Writer::tables(Bytes& out, size_t i, uint64_t shift, bool wide) const {
    static const std::vector<Sample> kNone;
    const std::vector<Sample>& samples = layout_ == Mp4Layout::Fragmented ? kNone : runs_[i].samples;
    // A list whose equal neighbours are one entry with a count.
    const auto counted = [&](auto valueOf) {
        const size_t at = out.size();
        put(out, 0, 4);
        uint32_t entries = 0;
        for (size_t from = 0; from < samples.size(); ++entries) {
            const uint32_t v = valueOf(from);
            size_t to = from + 1;
            while (to < samples.size() && valueOf(to) == v) ++to;
            put(out, to - from, 4);
            put(out, v, 4);
            from = to;
        }
        for (int k = 0; k < 4; ++k) out[at + static_cast<size_t>(k)] = static_cast<uint8_t>(entries >> (24 - 8 * k));
    };
    fullBox(out, fourcc("stts"), 0, 0, [&] { counted([&](size_t k) { return static_cast<uint32_t>(lasts(i, k)); }); });
    if (std::any_of(samples.begin(), samples.end(), [](const Sample& s) { return s.shown != 0; }))
        fullBox(out, fourcc("ctts"), 1, 0, [&] { counted([&](size_t k) { return static_cast<uint32_t>(samples[k].shown); }); });
    if (!std::all_of(samples.begin(), samples.end(), [](const Sample& s) { return s.key; }))
        fullBox(out, fourcc("stss"), 0, 0, [&] {
            put(out, static_cast<uint64_t>(std::count_if(samples.begin(), samples.end(), [](const Sample& s) { return s.key; })), 4);
            for (size_t k = 0; k < samples.size(); ++k)
                if (samples[k].key) put(out, k + 1, 4);
        });

    // A chunk is samples that lie one after another.
    std::vector<uint64_t> places;
    std::vector<uint32_t> counts;
    for (size_t k = 0; k < samples.size(); ++k) {
        if (k && samples[k - 1].offset + samples[k - 1].size == samples[k].offset) {
            ++counts.back();
            continue;
        }
        places.push_back(samples[k].offset + shift);
        counts.push_back(1);
    }
    fullBox(out, fourcc("stsc"), 0, 0, [&] {
        uint32_t entries = 0;
        for (size_t k = 0; k < counts.size(); ++k) entries += k == 0 || counts[k] != counts[k - 1];
        put(out, entries, 4);
        for (size_t k = 0; k < counts.size(); ++k) {
            if (k && counts[k] == counts[k - 1]) continue;
            put(out, k + 1, 4);
            put(out, counts[k], 4);
            put(out, 1, 4);
        }
    });
    fullBox(out, fourcc("stsz"), 0, 0, [&] {
        put(out, 0, 4);
        put(out, samples.size(), 4);
        for (const Sample& s : samples) put(out, s.size, 4);
    });
    fullBox(out, wide ? fourcc("co64") : fourcc("stco"), 0, 0, [&] {
        put(out, places.size(), 4);
        for (const uint64_t at : places) put(out, at, wide ? 8 : 4);
    });
}

void Mp4Writer::trackBox(Bytes& out, size_t i, uint64_t shift, bool wide) {
    const WriterTrack& track = tracks_[i];
    const TrackInfo& t = track.info;
    const Run& r = runs_[i];
    const bool picture = t.kind == TrackKind::Video, whole = layout_ != Mp4Layout::Fragmented;
    if (r.config.empty()) describe(i, {});

    // What is shown of it: from `from` of the media on, at `wait` of the movie.
    const int64_t delay = toScale(track.delay, r.scale), length = whole ? mediaLength(i) : 0;
    int64_t from = delay, wait = 0, shown = 0;
    if (whole && !r.samples.empty()) {
        const int64_t first = r.samples.front().dts;
        int64_t at = first + r.samples.front().shown, last = 0;
        for (size_t k = 0; k < r.samples.size(); ++k) {
            const Sample& s = r.samples[k];
            at = std::min(at, s.dts + s.shown);
            last = std::max(last, s.dts + s.shown + lasts(i, k));
        }
        from += at - first;
        wait = std::max<int64_t>(0, at);
        shown = std::max<int64_t>(0, last - at - delay - r.discard);
    }
    const auto ofMovie = [&](int64_t v) { return toScale(mp4Ns(v, r.scale), kMovieScale); };
    const int64_t waits = ofMovie(wait), shows = ofMovie(shown);

    box(out, fourcc("trak"), [&] {
        fullBox(out, fourcc("tkhd"), 1, 3, [&] {
            zeros(out, 16);
            put(out, t.id, 4);
            zeros(out, 4);
            put(out, static_cast<uint64_t>(waits + shows), 8);
            zeros(out, 8);
            put(out, 0, 2);
            put(out, 0, 2);
            put(out, picture ? 0 : 0x0100, 2);
            put(out, 0, 2);
            // Turned clockwise about its corner, and moved back to where it was.
            const int turn = ((t.rotationDegrees % 360) + 360) % 360;
            const int64_t w = t.width, h = t.height;
            const int64_t a = turn == 0 ? 1 : turn == 180 ? -1 : 0, b = turn == 90 ? 1 : turn == 270 ? -1 : 0;
            const int64_t x = turn == 90 ? h : turn == 180 ? w : 0, y = turn == 180 ? h : turn == 270 ? w : 0;
            for (const int64_t v : {a * 65536, b * 65536, int64_t{0}, -b * 65536, a * 65536, int64_t{0}, x * 65536, y * 65536, int64_t{1} << 30})
                put(out, static_cast<uint64_t>(v), 4);
            put(out, picture ? uint64_t{t.width} << 16 : 0, 4);
            put(out, picture ? uint64_t{t.height} << 16 : 0, 4);
        });
        if (wait > 0 || from > 0 || r.discard > 0)
            box(out, fourcc("edts"), [&] {
                fullBox(out, fourcc("elst"), 1, 0, [&] {
                    put(out, waits > 0 ? 2 : 1, 4);
                    if (waits > 0) {
                        put(out, static_cast<uint64_t>(waits), 8);
                        put(out, ~uint64_t{0}, 8);
                        put(out, 0x00010000, 4);
                    }
                    put(out, static_cast<uint64_t>(shows), 8);
                    put(out, static_cast<uint64_t>(from), 8);
                    put(out, 0x00010000, 4);
                });
            });
        box(out, fourcc("mdia"), [&] {
            fullBox(out, fourcc("mdhd"), 1, 0, [&] {
                zeros(out, 16);
                put(out, r.scale, 4);
                put(out, static_cast<uint64_t>(length), 8);
                const std::string& l = t.language;
                const bool said = l.size() == 3 && std::all_of(l.begin(), l.end(), [](char c) { return c >= 'a' && c <= 'z'; });
                put(out, said ? static_cast<uint64_t>((l[0] - 0x60) << 10 | (l[1] - 0x60) << 5 | (l[2] - 0x60)) : 0x55c4, 2);
                put(out, 0, 2);
            });
            fullBox(out, fourcc("hdlr"), 0, 0, [&] {
                zeros(out, 4);
                put(out, picture ? fourcc("vide") : fourcc("soun"), 4);
                zeros(out, 12);
                for (const char c : std::string_view("bro")) out.push_back(static_cast<uint8_t>(c));
                out.push_back(0);
            });
            box(out, fourcc("minf"), [&] {
                if (picture) fullBox(out, fourcc("vmhd"), 0, 1, [&] { zeros(out, 8); });
                else fullBox(out, fourcc("smhd"), 0, 0, [&] { zeros(out, 4); });
                box(out, fourcc("dinf"), [&] {
                    fullBox(out, fourcc("dref"), 0, 0, [&] {
                        put(out, 1, 4);
                        fullBox(out, fourcc("url "), 0, 1, [] {});   // in this file
                    });
                });
                box(out, fourcc("stbl"), [&] {
                    fullBox(out, fourcc("stsd"), 0, 0, [&] {
                        put(out, 1, 4);
                        entryBox(out, i);
                    });
                    tables(out, i, shift, wide);
                });
            });
        });
    });
}

/// Its samples lie `shift` further than where they were written.
Bytes Mp4Writer::movie(uint64_t shift, bool wide) {
    const bool whole = layout_ != Mp4Layout::Fragmented;
    Bytes out;
    box(out, fourcc("moov"), [&] {
        TimeNs length = 0;
        if (whole)
            for (size_t i = 0; i < runs_.size(); ++i) {
                if (runs_[i].samples.empty()) continue;
                const TimeNs end = mp4Ns(runs_[i].samples.front().dts + mediaLength(i), runs_[i].scale) - tracks_[i].delay;
                length = std::max(length, end - mp4Ns(runs_[i].discard, runs_[i].scale));
            }
        fullBox(out, fourcc("mvhd"), 1, 0, [&] {
            zeros(out, 16);
            put(out, kMovieScale, 4);
            put(out, static_cast<uint64_t>(toScale(length, kMovieScale)), 8);
            put(out, 0x00010000, 4);
            put(out, 0x0100, 2);
            zeros(out, 10);
            for (const uint32_t v : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) put(out, v, 4);
            zeros(out, 24);
            uint32_t next = 1;
            for (const WriterTrack& t : tracks_) next = std::max(next, t.info.id + 1);
            put(out, next, 4);
        });
        for (size_t i = 0; i < tracks_.size(); ++i) trackBox(out, i, shift, wide);
        if (whole) return;
        box(out, fourcc("mvex"), [&] {
            fullBox(out, fourcc("mehd"), 1, 0, [&] {
                lengthAt_ = out_.size() + out.size();
                put(out, 0, 8);
            });
            for (const WriterTrack& t : tracks_)
                fullBox(out, fourcc("trex"), 0, 0, [&] {
                    put(out, t.info.id, 4);
                    put(out, 1, 4);
                    zeros(out, 12);
                });
        });
    });
    return out;
}

// ── The packets ─────────────────────────────────────────────────────────────

void Mp4Writer::begin() {
    begun_ = true;
    Bytes out;
    box(out, fourcc("ftyp"), [&] {
        const bool pieces = layout_ == Mp4Layout::Fragmented;
        put(out, pieces ? fourcc("iso5") : fourcc("isom"), 4);
        put(out, 512, 4);
        put(out, fourcc("isom"), 4);
        put(out, pieces ? fourcc("iso6") : fourcc("iso2"), 4);
        if (std::any_of(tracks_.begin(), tracks_.end(), [](const WriterTrack& t) { return t.info.codec == Codec::AV1; })) put(out, fourcc("av01"), 4);
        put(out, fourcc("mp41"), 4);
    });
    moovAt_ = out.size();
    if (layout_ != Mp4Layout::Fragmented) {
        mdatAt_ = out.size();
        put(out, 1, 4);   // its size is in eight bytes, further on
        put(out, fourcc("mdat"), 4);
        put(out, 0, 8);
    }
    out_.write(out);
}

void Mp4Writer::add(const MediaPacket& p) {
    if (!p.data || finished_) return;
    size_t i = 0;
    while (i < tracks_.size() && tracks_[i].info.id != p.trackId) ++i;
    if (i == tracks_.size()) return;
    if (!begun_) begin();
    Run& r = runs_[i];
    const bool picture = tracks_[i].info.kind == TrackKind::Video;
    if (r.config.empty() && (!picture || p.keyframe)) describe(i, *p.data);

    Sample s;
    s.dts = toScale(p.dts, r.scale);
    s.shown = static_cast<int32_t>(std::clamp<int64_t>(toScale(p.pts, r.scale) - s.dts, -0x7fffffff, 0x7fffffff));
    s.size = static_cast<uint32_t>(p.data->size());
    s.lasts = p.duration > 0 ? toScale(p.duration, r.scale) : 0;
    s.key = p.keyframe || !picture;
    if (!r.samples.empty()) {
        s.dts = std::max(s.dts, r.samples.back().dts);
        r.step = s.dts - r.samples.back().dts;
    }
    r.discard = p.discard > 0 ? toScale(p.discard, r.scale) : 0;

    if (layout_ != Mp4Layout::Fragmented) {
        s.offset = out_.size();
        out_.write(*p.data);
        r.samples.push_back(s);
        return;
    }
    const bool pictures = std::any_of(tracks_.begin(), tracks_.end(), [](const WriterTrack& t) { return t.info.kind == TrackKind::Video; });
    const bool any = std::any_of(runs_.begin(), runs_.end(), [](const Run& one) { return !one.samples.empty(); });
    if (any && (pictures ? picture && p.keyframe && !r.samples.empty() : p.dts - fragmentBegan_ >= kLongestSound)) {
        // The one before it lasts until this.
        if (!r.samples.empty()) r.samples.back().lasts = s.dts - r.samples.back().dts;
        flushFragment();
    }
    if (std::none_of(runs_.begin(), runs_.end(), [](const Run& one) { return !one.samples.empty(); })) fragmentBegan_ = p.dts;
    s.offset = r.data.size();
    append(r.data, *p.data);
    r.samples.push_back(s);
}

void Mp4Writer::flushFragment() {
    if (std::none_of(runs_.begin(), runs_.end(), [](const Run& r) { return !r.samples.empty(); })) return;
    if (fragments_ == 0) out_.write(movie(0, false));
    ++fragments_;
    Bytes out;
    std::vector<std::pair<size_t, uint64_t>> places;   // where a run's place is to be said, and its place in mdat
    uint64_t data = 0;
    box(out, fourcc("moof"), [&] {
        fullBox(out, fourcc("mfhd"), 0, 0, [&] { put(out, fragments_, 4); });
        for (size_t i = 0; i < runs_.size(); ++i) {
            Run& r = runs_[i];
            if (r.samples.empty()) continue;
            box(out, fourcc("traf"), [&] {
                fullBox(out, fourcc("tfhd"), 0, 0x020000, [&] { put(out, tracks_[i].info.id, 4); });
                fullBox(out, fourcc("tfdt"), 1, 0, [&] { put(out, static_cast<uint64_t>(std::max<int64_t>(0, r.samples.front().dts)), 8); });
                // A place, and of each sample its duration, size, flags, and how much later it is shown.
                fullBox(out, fourcc("trun"), 1, 0x000f01, [&] {
                    put(out, r.samples.size(), 4);
                    places.emplace_back(out.size(), data);
                    put(out, 0, 4);
                    for (size_t k = 0; k < r.samples.size(); ++k) {
                        const Sample& s = r.samples[k];
                        const bool last = k + 1 == r.samples.size();
                        put(out, static_cast<uint64_t>(std::max<int64_t>(0, lasts(i, k) - (last ? r.discard : 0))), 4);
                        put(out, s.size, 4);
                        put(out, s.key ? 0x02000000 : 0x01010000, 4);
                        put(out, static_cast<uint32_t>(s.shown), 4);
                    }
                });
            });
            data += r.data.size();
        }
    });
    const bool large = data + 8 > kNarrow;
    for (const auto& [at, of] : places) {
        const uint64_t from = out.size() + (large ? 16 : 8) + of;
        for (int k = 0; k < 4; ++k) out[at + static_cast<size_t>(k)] = static_cast<uint8_t>(from >> (24 - 8 * k));
    }
    put(out, large ? 1 : data + 8, 4);
    put(out, fourcc("mdat"), 4);
    if (large) put(out, data + 16, 8);
    out_.write(out);
    for (Run& r : runs_) {
        out_.write(r.data);
        r.data.clear();
        r.samples.clear();
    }
}

Bytes Mp4Writer::take() {
    if (layout_ == Mp4Layout::Fragmented) flushFragment();
    else if (!finished_) return {};
    return out_.take();
}

bool Mp4Writer::finish(TimeNs length) {
    if (finished_) return lastError_.empty();
    if (!begun_ && !out_.isFile()) {
        finished_ = true;
        return lastError_.empty();
    }
    if (!begun_) begin();
    finished_ = true;
    if (layout_ == Mp4Layout::Fragmented) {
        flushFragment();
        if (fragments_ == 0) out_.write(movie(0, false));
        if (out_.isFile() && length > 0) {
            Bytes n;
            put(n, static_cast<uint64_t>(toScale(length, kMovieScale)), 8);
            out_.rewrite(lengthAt_, n);
        }
    } else {
        Bytes size;
        put(size, out_.size() - mdatAt_, 8);
        out_.rewrite(mdatAt_ + 8, size);
        if (layout_ == Mp4Layout::Plain) {
            out_.write(movie(0, out_.size() > kNarrow));
        } else {
            // As long wherever its samples lie, once it is settled how wide their places are.
            bool wide = out_.size() > kNarrow;
            uint64_t room = movie(0, wide).size();
            if (!wide && out_.size() + room > kNarrow) {
                wide = true;
                room = movie(0, wide).size();
            }
            const Bytes header = movie(room, wide);
            out_.makeRoom(moovAt_, room);
            out_.rewrite(moovAt_, header);
        }
    }
    if (out_.isFile()) return closed();
    if (!out_.ok() && lastError_.empty()) lastError_ = "it could not be put together";
    return lastError_.empty();
}

} // namespace bro::video
