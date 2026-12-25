#include "bronze_host/host_media.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_access.h"
#include "util/asset_path.h"

#include <cctype>
#include <cmath>
#include <string>
#include <vector>
#include "video/audio_decoder.h"
#include "video/media_analysis.h"
#include "video/media_backend.h"
#include "video/media_support.h"
#include "video/media_source.h"
#include "video/video_decoder.h"
#include "video/frame_reader.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_rooted.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include "broaudio/io/audio_tags.h"

namespace bro::bronze_host {

namespace {

static bool hasScheme(const std::string& src) {
    size_t i = 0;
    while (i < src.size() && (std::isalpha(static_cast<unsigned char>(src[i])) ||
                              (i > 0 && (std::isdigit(static_cast<unsigned char>(src[i])) ||
                                         src[i] == '+' || src[i] == '-' || src[i] == '.'))))
        ++i;
    return i > 1 && src.compare(i, 3, "://") == 0;
}

static std::string resolveMediaPath(const std::string& src) {
    if (src.size() >= 2 && src[1] == ':') return src;
    if (!src.empty() && (src[0] == '/' || src[0] == '\\')) return src;
    if (hasScheme(src)) return src;
    return util::resolveAssetPath(src);
}

// The file (or URL) the app named, resolved, after the host's access gate
// allowed reading it (host_access.h): a refusal is thrown.
static std::string readableMediaPath(const std::string& src) {
    std::string path = resolveMediaPath(src);
    if (hasScheme(path)) requireNetAccess(path);
    else requirePathAccess(path, false);
    return path;
}

static int intOption(Value opts, const char* name, int fallback) {
    if (!ev::isObject(opts)) return fallback;
    Value v = ev::getProperty(opts, name);
    if (!ev::isUndefined(v) && !ev::isNull(v)) {
        return satCast<int>(ev::toDouble(v));
    }
    return fallback;
}

static double numOption(Value opts, const char* name, double fallback) {
    if (!ev::isObject(opts)) return fallback;
    Value v = ev::getProperty(opts, name);
    if (!ev::isUndefined(v) && !ev::isNull(v)) {
        return ev::toDouble(v);
    }
    return fallback;
}

static video::Window windowOption(Value opts) {
    const double from = numOption(opts, "from", 0.0);
    const double to = numOption(opts, "to", 0.0);
    video::Window w;
    if (from > 0.0) w.fromNs = static_cast<video::TimeNs>(from * 1e9);
    if (to > 0.0) w.toNs = static_cast<video::TimeNs>(to * 1e9);
    return w;
}

static Value js_media_peaks(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("peaks(path, options)");
    std::string rawPath = ev::toUtf8(a[0]);
    std::string path = readableMediaPath(rawPath);

    int buckets = a.size() >= 2 ? intOption(a[1], "buckets", 2048) : 2048;
    if (buckets < 1) buckets = 1;
    if (buckets > (1 << 20)) buckets = 1 << 20;
    video::Window window = a.size() >= 2 ? windowOption(a[1]) : video::Window{};

    video::AudioPeaks peaks;
    if (!video::analyzeAudioPeaks(path, buckets, peaks, window)) return ev::null();

    ObjectBuilder out;
    out.set("sampleRate", ev::fromDouble(static_cast<double>(peaks.sampleRate)));
    out.set("channels", ev::fromDouble(static_cast<double>(peaks.channels)));
    out.set("duration", ev::fromDouble(peaks.durationNs / 1e9));
    out.set("from", ev::fromDouble(peaks.fromNs / 1e9));
    out.set("to", ev::fromDouble(peaks.toNs / 1e9));
    out.set("buckets", ev::fromDouble(static_cast<double>(peaks.maxv.size())));
    out.set("min", makeFloat32Array(peaks.minv));
    out.set("max", makeFloat32Array(peaks.maxv));
    out.set("rms", makeFloat32Array(peaks.rms));
    return out.get();
}

static Value js_media_thumbnails(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("thumbnails(path, options)");
    std::string rawPath = ev::toUtf8(a[0]);
    std::string path = readableMediaPath(rawPath);

    int count = a.size() >= 2 ? intOption(a[1], "count", 24) : 24;
    int height = a.size() >= 2 ? intOption(a[1], "height", 72) : 72;
    count = count < 1 ? 1 : (count > 4096 ? 4096 : count);
    height = height < 1 ? 1 : (height > 2048 ? 2048 : height);
    video::Window window = a.size() >= 2 ? windowOption(a[1]) : video::Window{};

    video::ThumbnailStrip strip;
    if (!video::grabThumbnails(path, count, height, strip, window)) return ev::null();

    // Each array is made as it is stored, so none is held across another's
    // allocation.
    ObjectBuilder out;
    out.set("width", ev::fromDouble(strip.width));
    out.set("height", ev::fromDouble(strip.height));
    out.set("count", ev::fromDouble(strip.count));
    out.set("rotation", ev::fromDouble(strip.rotationDegrees));
    out.set("times", hostArrayOf(strip.times.size(), [&](size_t i) -> Value {
        return ev::fromDouble(strip.times[i] / 1e9);
    }));
    // Clamped bytes, as ImageData wants them: `new ImageData(strip.data, ...)`.
    Value data = ev::createTypedArray(ev::elements::Uint8Clamped,
                                      static_cast<uint32_t>(strip.rgba.size()));
    if (!strip.rgba.empty())
        ev::fillTypedArray(data, std::span<const uint8_t>(strip.rgba.data(), strip.rgba.size()));
    out.set("data", data);
    return out.get();
}

// bro.media.decodeAudio(path) -> { sampleRate, channels, samples } | null: the
// whole audio track, a video file's included.
static Value js_media_decodeAudio(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("decodeAudio(path)");
    std::string path = readableMediaPath(ev::toUtf8(a[0]));
    video::AudioPcm pcm;
    if (!video::decodeAudioTrack(path, pcm)) return ev::null();
    ObjectBuilder out;
    out.set("sampleRate", ev::fromDouble(pcm.sampleRate));
    out.set("channels", ev::fromDouble(pcm.channels));
    out.set("duration", ev::fromDouble(double(pcm.samples.size()) / pcm.channels / pcm.sampleRate));
    out.set("samples", makeFloat32Array(pcm.samples));
    return out.get();
}

// bro.media.openVideo(path) -> VideoReader: a video's pictures by time, for an
// editor (video/frame_reader.h).
static HostClass g_videoReaderClass;

static video::VideoFrameReader* getVideoReader(Value v) {
    return static_cast<video::VideoFrameReader*>(g_videoReaderClass.unwrap(v));
}

static Value js_media_openVideo(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("openVideo(path)");
    std::string path = readableMediaPath(ev::toUtf8(a[0]));
    auto reader = std::make_unique<video::VideoFrameReader>();
    std::string why;
    if (!reader->open(path, why)) return ev::throwError("bro.media.openVideo: " + why + ": " + path);
    const double w = reader->width(), h = reader->height(), dur = reader->duration() / 1e9;
    const double fps = reader->frameRate(), rot = reader->rotation();
    ev::Persistent handle(g_videoReaderClass.createInstance(std::move(reader)));
    ev::setProperty(handle.get(), "width", ev::fromDouble(w));
    ev::setProperty(handle.get(), "height", ev::fromDouble(h));
    ev::setProperty(handle.get(), "duration", ev::fromDouble(dur));
    ev::setProperty(handle.get(), "frameRate", ev::fromDouble(fps));
    ev::setProperty(handle.get(), "rotation", ev::fromDouble(rot));
    return handle.get();
}

static void decorateVideoReader(ObjectBuilder& proto) {
    // frameAt(seconds, { width, height, into }) -> { time, width, height, data }
    proto.def("frameAt", 2, [](Value thisVal, std::span<const Value> a) -> Value {
        auto* r = getVideoReader(thisVal);
        if (!r) return ev::throwTypeError("VideoReader.frameAt: invalid this");
        const double secs = !a.empty() && ev::isNumber(a[0]) ? ev::toDouble(a[0]) : 0.0;
        const Rooted opts(a.size() >= 2 ? a[1] : ev::undefined());
        int w = std::clamp(intOption(opts.get(), "width", 0), 0, 16384);
        int h = std::clamp(intOption(opts.get(), "height", 0), 0, 16384);
        if (w > 0 && h <= 0) h = std::max(1, static_cast<int>(std::lround(double(w) * r->height() / r->width())));
        if (h > 0 && w <= 0) w = std::max(1, static_cast<int>(std::lround(double(h) * r->width() / r->height())));
        std::vector<uint8_t> rgba;
        video::TimeNs pts = 0;
        const auto t = static_cast<video::TimeNs>(std::max(0.0, secs) * 1e9);
        if (!r->frameAt(t, w, h, rgba, pts)) return ev::null();
        if (w <= 0) { w = r->width(); h = r->height(); }
        ObjectBuilder out;
        out.set("time", ev::fromDouble(pts / 1e9));
        out.set("width", ev::fromDouble(w));
        out.set("height", ev::fromDouble(h));
        // `into`: a Uint8Array of exactly width * height * 4, filled in place.
        Value into = ev::isObject(opts.get()) ? ev::getProperty(opts.get(), "into") : ev::undefined();
        auto info = ev::typedArrayInfo(into);
        if (info.data && info.byteLength == rgba.size()) {
            std::memcpy(info.data, rgba.data(), rgba.size());
            out.set("data", into);
        } else {
            out.set("data", makeUint8Array(rgba));
        }
        return out.get();
    });
}

#ifndef BROAUDIO_HAS_OPUS
#define BROAUDIO_HAS_OPUS 0
#endif



static Value js_media_canDecode(Value, std::span<const Value> a) {
    if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("canDecode(type)");
    return ev::fromUtf8(video::audioDecodeSupport(ev::toUtf8(a[0])));
}

// bro.media.tags(path): a music file's tags, length and format, read by
// broaudio's tag reader (headers and tag blocks only, never the audio).
static Value js_media_tags(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("tags(path)");
    const std::string path = readableMediaPath(ev::toUtf8(a[0]));
    broaudio::AudioTags t;
    if (!broaudio::readAudioTags(path.c_str(), t)) return ev::null();

    // Each value is made as it is stored, so none is held across another's allocation.
    ObjectBuilder out;
    auto str = [&](const char* name, const std::string& s) { out.set(name, ev::fromUtf8(s)); };
    auto num = [&](const char* name, double v) { out.set(name, ev::fromDouble(v)); };
    str("title", t.title);
    str("artist", t.artist);
    str("album", t.album);
    str("albumArtist", t.albumArtist);
    num("track", t.track);
    num("trackTotal", t.trackTotal);
    num("disc", t.disc);
    num("discTotal", t.discTotal);
    num("year", t.year);
    str("genre", t.genre);
    num("duration", t.duration);
    num("sampleRate", t.sampleRate);
    num("channels", t.channels);
    num("bitrate", t.bitrate);
    str("codec", t.codec);
    str("container", t.container);
    if (t.hasPicture) {
        ObjectBuilder pic;
        pic.set("mime", ev::fromUtf8(t.picture.mime));
        pic.set("bytes", makeUint8Array(t.picture.bytes));
        out.set("picture", pic.get());
    } else {
        out.set("picture", ev::null());
    }
    return out.get();
}

static const char* codecName(video::Codec codec) {
    switch (codec) {
        case video::Codec::VP8: return "vp8";
        case video::Codec::VP9: return "vp9";
        case video::Codec::AV1: return "av1";
        case video::Codec::H264: return "h264";
        case video::Codec::H265: return "h265";
        case video::Codec::MPEG2Video: return "mpeg2";
        case video::Codec::MPEG4: return "mpeg4";
        case video::Codec::ProRes: return "prores";
        case video::Codec::Opus: return "opus";
        case video::Codec::Vorbis: return "vorbis";
        case video::Codec::AAC: return "aac";
        case video::Codec::MP3: return "mp3";
        case video::Codec::FLAC: return "flac";
        case video::Codec::AC3: return "ac3";
        case video::Codec::EAC3: return "eac3";
        case video::Codec::PCM: return "pcm";
        case video::Codec::Unknown:
        case video::Codec::Other: break;
    }
    return "";
}

static Value trackValue(const video::TrackInfo& t) {
    ObjectBuilder out;
    auto num = [](ObjectBuilder& o, const char* name, double v) { o.set(name, ev::fromDouble(v)); };
    auto str = [&](const char* name, const std::string& s) { out.set(name, ev::fromUtf8(s)); };
    const bool pictures = t.kind == video::TrackKind::Video;
    num(out, "id", t.id);
    str("kind", pictures ? "video" : "audio");
    str("codec", codecName(t.codec));
    str("codecName", t.codecName);
    str("language", t.language);
    num(out, "duration", t.durationNs / 1e9);
    out.set("encrypted", ev::fromBool(t.encrypted));
    if (!pictures) {
        num(out, "sampleRate", t.sampleRate);
        num(out, "channels", t.channels);
        return out.get();
    }
    num(out, "width", t.width);
    num(out, "height", t.height);
    num(out, "frameRate", t.frameRate);
    num(out, "rotation", t.rotationDegrees);
    out.set("alpha", ev::fromBool(t.alpha));
    ObjectBuilder colour;
    num(colour, "primaries", t.colour.primaries);
    num(colour, "transfer", t.colour.transfer);
    num(colour, "matrix", t.colour.matrix);
    colour.set("fullRange", ev::fromBool(t.colour.fullRange));
    out.set("colour", colour.get());
    if (!t.hdr.mastering() && !t.hdr.light()) {
        out.set("hdr", ev::null());
        return out.get();
    }
    ObjectBuilder hdr;
    num(hdr, "maxLuminance", t.hdr.maxLuminance);
    num(hdr, "minLuminance", t.hdr.minLuminance);
    num(hdr, "maxContentLight", t.hdr.maxContentLight);
    num(hdr, "maxAverageLight", t.hdr.maxAverageLight);
    out.set("hdr", hdr.get());
    return out.get();
}

// bro.media.probe(path): what a container says of itself, with nothing decoded.
static Value js_media_probe(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("probe(path)");
    const std::string path = readableMediaPath(ev::toUtf8(a[0]));
    for (const video::MediaBackend& backend : video::mediaBackends()) {
        const auto source = backend.open ? backend.open(path) : nullptr;
        if (!source) continue;
        const std::vector<video::TrackInfo> tracks = source->tracks();
        const video::MediaRemarks remarks = source->remarks();
        video::TimeNs length = 0;
        for (const auto& t : tracks) length = std::max(length, t.durationNs);
        ObjectBuilder out;
        out.set("container", ev::fromUtf8(backend.name));
        out.set("duration", ev::fromDouble(length / 1e9));
        out.set("tracks", hostArrayOf(tracks.size(), [&](size_t i) -> Value { return trackValue(tracks[i]); }));
        out.set("chapters", hostArrayOf(remarks.chapters.size(), [&](size_t i) -> Value {
            const video::MediaChapter& c = remarks.chapters[i];
            ObjectBuilder one;
            one.set("start", ev::fromDouble(c.start / 1e9));
            one.set("end", ev::fromDouble(c.end / 1e9));
            one.set("title", ev::fromUtf8(c.title));
            return one.get();
        }));
        out.set("tags", hostArrayOf(remarks.tags.size(), [&](size_t i) -> Value {
            ObjectBuilder one;
            one.set("name", ev::fromUtf8(remarks.tags[i].first));
            one.set("value", ev::fromUtf8(remarks.tags[i].second));
            return one.get();
        }));
        return out.get();
    }
    return ev::null();
}

} // namespace

Value makeBroMediaValue() {
    ObjectBuilder media;
    media.set("available", ev::fromBool(true));
    media.def("peaks", 2, js_media_peaks);
    media.def("thumbnails", 2, js_media_thumbnails);
    media.def("tags", 1, js_media_tags);
    media.def("probe", 1, js_media_probe);
    media.def("canDecode", 1, js_media_canDecode);
    if (!g_videoReaderClass.installed()) g_videoReaderClass.install("VideoReader", 0, nullptr, decorateVideoReader, false);
    media.def("openVideo", 1, js_media_openVideo);
    media.def("decodeAudio", 1, js_media_decodeAudio);
    return media.get();
}

} // namespace bro::bronze_host
