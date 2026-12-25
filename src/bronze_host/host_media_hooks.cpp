// `__bro_media`: the codecs as sessions, each on a thread of its own
// (video/codec_session.h), for the classes in js/.
//   videoEncoder({vp8, width, height, fps, bitrate, constant, realtime})
//   audioEncoder(rate, channels, bitrate, {constant, and AudioEncoder's `opus` options})
//   videoDecoder(codec, width, height, description, colorSpace)
//   audioDecoder(codec, rate, channels, description)   "opus", "mp4a.*", "adts", "mp3", "flac", "ulaw", "alaw", "pcm-*"
//   recorder({video, vp8, videoBitrate, audio, audioBitrate})
//   images(bytes)                      -> a session
//   trust(event)                       isTrusted is true from here on (dispatchEvent() begins by making it false)
//   decodes(codec)                     whether this machine has a decoder for "vp9", "h264", "mp4a.40.2"...
//   canPlay(type)                      whether canPlayType() says anything but ""
//   deviceLimits(codec, depth), softwareSpeed(codec)   as in video/decode_limits.h; null where no device decodes it
// A session: picture(frame, timestamp, duration, key), sound(samples, timestamp, rate, channels),
// stretch(media, length, timestamp, speed), chunk(bytes, timestamp, duration, key), frame(index, token),
// flush(token, last, timestamp), busy(), poll() for what came since (null once closed), close(). Times are
// in microseconds; a duration of -1 is one that was not said. The modules put videoEncoderOf, packMedia,
// unpackMedia, closeMedia, extendMediaStream, resetCodecs and resetCapture on it.

#include "bronze_host/host_media_hooks.h"

#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_media_devices.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "broimage/codec.h"
#include "embed/embed_events.h"
#include "engine/engine.h"
#include "render/image_codecs.h"
#include "video/audio_decoder.h"
#include "video/codec_works.h"
#include "video/decode_limits.h"
#include "video/media_support.h"
#include "video/packet_decoders.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_webcodecs_data_main();
extern "C" void bro_codecs_main();
extern "C" void bro_image_decoder_main();
extern "C" void bro_media_capabilities_main();
extern "C" void bro_media_capture_main();
extern "C" void bro_media_recorder_main();
extern "C" void bro_media_play_main();
extern "C" void bro_media_tracks_main();
extern "C" void bro_media_source_main();
extern "C" void bro_media_devices_main();
extern "C" void bro_webvtt_main();
extern "C" void bro_text_tracks_main();
extern "C" void bro_cue_display_main();
extern "C" void bro_media_controls_main();

namespace bro::bronze_host {

namespace {

using video::CodecJob;
using video::CodecOutput;
using Kind = CodecJob::Kind;

/// An image file's frames, one job each: the first gives the file, and is
/// answered with a Chunk saying how many frames (timestampUs) and plays
/// (durationUs, 0 for ever) it has; the others name a frame (mediaUs), and are
/// answered with it, or an Error of their token.
class ImageWork final : public video::CodecWork {
public:
    bool run(CodecJob& job, const video::CodecSink& sink, std::string& error) override {
        if (job.kind == Kind::Chunk) {
            frames_ = broimage::open_frames(std::make_shared<const std::vector<uint8_t>>(std::move(job.bytes)), &error);
            if (!frames_) return false;
            CodecOutput out;
            out.kind = CodecOutput::Kind::Chunk;
            out.timestampUs = std::max(1, frames_->frame_count());
            out.durationUs = frames_->loop_count();
            sink.give(std::move(out));
            return true;
        }
        if (job.kind != Kind::Picture || !frames_) return true;
        CodecOutput out;
        out.token = job.token;
        if (job.mediaUs < next_) {
            frames_->rewind();
            next_ = at_ = 0;
        }
        broimage::AnimationFrame frame;
        std::string why;
        while (next_ <= job.mediaUs) {
            if (sink.stopping()) return true;
            if (!frames_->next(frame, &why)) {
                frames_->rewind();
                next_ = at_ = 0;
                out.kind = CodecOutput::Kind::Error;
                out.text = why.empty() ? "the image has no such frame" : why;
                sink.give(std::move(out));
                return true;
            }
            // Browsers show a frame of no more than 10 ms for 100.
            out.durationUs = (frame.delay_ms <= 10 ? 100 : frame.delay_ms) * 1000LL;
            out.timestampUs = at_;
            at_ += out.durationUs;
            ++next_;
        }
        if (frames_->frame_count() <= 1) out.durationUs = -1;
        auto picture = std::make_shared<video::Picture>();
        picture->width = frames_->width();
        picture->height = frames_->height();
        picture->bytes = std::move(frame.rgba);
        out.kind = CodecOutput::Kind::Picture;
        out.picture = std::move(picture);
        sink.give(std::move(out));
        return true;
    }

private:
    std::unique_ptr<broimage::FrameDecoder> frames_;
    int64_t next_ = 0, at_ = 0;
};

/// A session as the page holds it: closed by the page, or for it.
struct Held {
    std::unique_ptr<video::CodecSession> session;
};
using HeldRef = std::shared_ptr<Held>;

HostClass g_sessionClass;

/// This thread's. (The page's are closed before the engine they may use goes.)
std::vector<std::weak_ptr<Held>>& sessions() {
    thread_local std::vector<std::weak_ptr<Held>> all;
    return all;
}

void closeSessions() {
    const auto all = std::exchange(sessions(), {});
    for (const auto& weak : all)
        if (const HeldRef held = weak.lock()) held->session.reset();
}

video::CodecSession* sessionOf(Value v) {
    auto* held = static_cast<HeldRef*>(g_sessionClass.unwrap(v));
    return held ? (*held)->session.get() : nullptr;
}

int64_t micros(std::span<const Value> a, size_t i) { return satCast<int64_t>(numAt(a, i)); }

Value outputValue(CodecOutput& out) {
    ObjectBuilder o;
    const auto times = [&] {
        o.set("timestamp", ev::fromDouble(static_cast<double>(out.timestampUs)));
        o.set("duration", ev::fromDouble(static_cast<double>(out.durationUs)));
    };
    switch (out.kind) {
        case CodecOutput::Kind::Taken:
            o.set("kind", "taken");
            break;
        case CodecOutput::Kind::Picture: {
            o.set("kind", "picture");
            o.set("token", ev::fromDouble(out.token));
            std::optional<int64_t> lasts;
            if (out.durationUs >= 0) lasts = out.durationUs;
            o.set("frame", makeVideoFrame(std::move(out.picture), out.timestampUs, lasts));
            break;
        }
        case CodecOutput::Kind::Sound:
            o.set("kind", "sound");
            times();
            o.set("rate", ev::fromDouble(out.rate));
            o.set("channels", ev::fromDouble(out.channels));
            o.set("samples", makeFloat32Array(out.samples));
            break;
        case CodecOutput::Kind::Chunk:
            o.set("kind", "chunk");
            times();
            o.set("key", ev::fromBool(out.key));
            o.set("token", ev::fromDouble(out.token));
            o.set("bytes", makeUint8Array(out.bytes));
            if (!out.description.empty()) o.set("description", makeUint8Array(out.description));
            break;
        case CodecOutput::Kind::Flushed:
            o.set("kind", "flushed");
            o.set("token", ev::fromDouble(out.token));
            break;
        case CodecOutput::Kind::Error:
            o.set("kind", "error");
            o.set("token", ev::fromDouble(out.token));
            o.set("message", out.text);
            break;
    }
    return o.get();
}

void decorateSession(ObjectBuilder& b) {
    b.def("picture", 4, [](Value t, std::span<const Value> a) {
        const HostVideoFrame* f = hostVideoFrameOf(argAt(a, 0));
        if (!f || !f->picture) return ev::throwTypeError("needs a VideoFrame that is not closed");
        CodecJob job;
        job.kind = Kind::Picture;
        job.picture = f->visible();
        job.timestampUs = micros(a, 1);
        job.durationUs = micros(a, 2);
        job.key = boolAt(a, 3);
        if (auto* s = sessionOf(t)) s->post(std::move(job));
        return ev::undefined();
    });
    b.def("sound", 4, [](Value t, std::span<const Value> a) {
        CodecJob job;
        job.kind = Kind::Sound;
        job.timestampUs = micros(a, 1);
        job.rate = u32At(a, 2);
        job.channels = u32At(a, 3);
        if (!readFloatVector(argAt(a, 0), job.samples)) return ev::throwTypeError("needs a Float32Array of samples");
        if (auto* s = sessionOf(t)) s->post(std::move(job));
        return ev::undefined();
    });
    b.def("stretch", 4, [](Value t, std::span<const Value> a) {
        CodecJob job;
        job.kind = Kind::Sound;
        job.mediaUs = micros(a, 0);
        job.durationUs = micros(a, 1);
        job.timestampUs = micros(a, 2);
        job.speed = numAt(a, 3);
        if (auto* s = sessionOf(t)) s->post(std::move(job));
        return ev::undefined();
    });
    b.def("chunk", 4, [](Value t, std::span<const Value> a) {
        CodecJob job;
        job.kind = Kind::Chunk;
        job.timestampUs = micros(a, 1);
        job.durationUs = micros(a, 2);
        job.key = boolAt(a, 3);
        const uint8_t* data = nullptr;
        size_t size = 0, element = 0;
        if (!bufferBytes(argAt(a, 0), &data, &size, &element)) return ev::throwTypeError("needs a chunk's bytes");
        job.bytes.assign(data, data + size);
        if (auto* s = sessionOf(t)) s->post(std::move(job));
        return ev::undefined();
    });
    b.def("frame", 2, [](Value t, std::span<const Value> a) {
        CodecJob job;
        job.kind = Kind::Picture;
        job.mediaUs = micros(a, 0);
        job.token = u32At(a, 1);
        if (auto* s = sessionOf(t)) s->post(std::move(job));
        return ev::undefined();
    });
    b.def("flush", 3, [](Value t, std::span<const Value> a) {
        CodecJob job;
        job.kind = Kind::Flush;
        job.token = u32At(a, 0);
        job.last = boolAt(a, 1);
        job.timestampUs = micros(a, 2);
        if (auto* s = sessionOf(t)) s->post(std::move(job));
        return ev::undefined();
    });
    b.def("busy", 0, [](Value t, std::span<const Value>) {
        auto* s = sessionOf(t);
        return ev::fromBool(s && s->busy());
    });
    b.def("poll", 0, [](Value t, std::span<const Value>) {
        auto* s = sessionOf(t);
        if (!s) return ev::null();
        std::vector<CodecOutput> got = s->take();
        return hostArrayOf(got.size(), [&got](size_t i) { return outputValue(got[i]); });
    });
    b.def("close", 0, [](Value t, std::span<const Value>) {
        if (auto* held = static_cast<HeldRef*>(g_sessionClass.unwrap(t))) (*held)->session.reset();
        return ev::undefined();
    });
}

int intOf(Value from, const char* key) {
    const Value v = ev::getProperty(from, key);
    return ev::isUndefined(v) || ev::isNull(v) || ev::isObject(v) ? 0 : satCast<int>(ev::toDouble(v));
}
bool boolOf(Value from, const char* key) { return ev::toBool(ev::getProperty(from, key)); }

std::vector<uint8_t> bytesOf(Value v) {
    const uint8_t* data = nullptr;
    size_t size = 0, element = 0;
    if (!bufferBytes(v, &data, &size, &element)) return {};
    return {data, data + size};
}

video::Codec codecNamed(const std::string& name) {
    using video::Codec;
    if (name == "vp8") return Codec::VP8;
    if (name == "vp9") return Codec::VP9;
    if (name == "av1") return Codec::AV1;
    if (name == "h264") return Codec::H264;
    if (name == "h265") return Codec::H265;
    return Codec::Unknown;
}

/// What is said of a stream's colours, where the stream does not say.
video::PictureColour colourSaid(Value space) {
    video::PictureColour c;
    if (!ev::isObject(space)) return c;
    const auto said = [&](const char* key) {
        const Value v = ev::getProperty(space, key);
        return ev::isString(v) ? ev::toUtf8(v) : std::string();
    };
    const std::string primaries = said("primaries"), transfer = said("transfer"), matrix = said("matrix");
    if (primaries == "bt709") c.primaries = 1;
    if (primaries == "bt470bg") c.primaries = 5;
    if (primaries == "smpte170m") c.primaries = 6;
    if (primaries == "bt2020") c.primaries = 9;
    if (transfer == "bt709") c.transfer = 1;
    if (transfer == "smpte170m") c.transfer = 6;
    if (transfer == "iec61966-2-1") c.transfer = 13;
    if (transfer == "pq") c.transfer = 16;
    if (transfer == "hlg") c.transfer = 18;
    if (matrix == "bt709") c.matrix = 1;
    if (matrix == "bt470bg") c.matrix = 5;
    if (matrix == "smpte170m") c.matrix = 6;
    if (matrix == "bt2020-ncl") c.matrix = 9;
    c.fullRange = ev::toBool(ev::getProperty(space, "fullRange"));
    return c;
}

void addCodecHooks(ObjectBuilder& b) {
    b.def("trust", 1, [](Value, std::span<const Value> a) {
        if (const Value event = argAt(a, 0); ev::isEvent(event)) ev::setEventFlags(event, ev::EventFlag::Trusted, true);
        return ev::undefined();
    });
    b.def("videoEncoder", 1, [](Value, std::span<const Value> a) {
        const Value c = argAt(a, 0);
        if (!ev::isObject(c)) return ev::throwTypeError("needs a config");
        video::VpxSettings s;
        s.vp8 = boolOf(c, "vp8");
        s.width = intOf(c, "width");
        s.height = intOf(c, "height");
        if (const int fps = intOf(c, "fps"); fps > 0) s.fps = fps;
        if (const int bits = intOf(c, "bitrate"); bits > 0) s.bitrateKbps = std::max(1, bits / 1000);
        s.constantRate = boolOf(c, "constant");
        s.realtime = boolOf(c, "realtime");
        return makeCodecSession(video::videoEncodeWork(s));
    });
    b.def("audioEncoder", 3, [](Value, std::span<const Value> a) {
        video::OpusSettings s;
        s.rate = satCast<int>(numAt(a, 0));
        s.channels = satCast<int>(numAt(a, 1));
        s.bitrate = satCast<int>(numAt(a, 2));
        if (const ev::Persistent how(argAt(a, 3)); ev::isObject(how.get())) {
            s.constantRate = boolOf(how.get(), "constant");
            if (const int us = intOf(how.get(), "frameDuration"); us > 0) s.packetUs = us;
            if (!ev::isUndefined(ev::getProperty(how.get(), "complexity"))) s.complexity = intOf(how.get(), "complexity");
            s.lossPercent = intOf(how.get(), "packetlossperc");
            s.repair = boolOf(how.get(), "useinbandfec");
            s.skipSilence = boolOf(how.get(), "usedtx");
            const auto is = [&](const char* key, const char* name) {
                const Value v = ev::getProperty(how.get(), key);
                return ev::isString(v) && ev::toUtf8(v) == name;
            };
            using Opus = video::OpusSettings;
            if (is("application", "voip")) s.application = Opus::For::Voip;
            if (is("application", "lowdelay")) s.application = Opus::For::LowDelay;
            if (is("signal", "music")) s.signal = Opus::Signal::Music;
            if (is("signal", "voice")) s.signal = Opus::Signal::Voice;
        }
        return makeCodecSession(video::audioEncodeWork(s));
    });
    b.def("videoDecoder", 5, [](Value, std::span<const Value> a) {
        video::TrackInfo t;
        t.id = 1;
        t.codec = codecNamed(ev::toUtf8(argAt(a, 0)));
        t.width = u32At(a, 1);
        t.height = u32At(a, 2);
        t.codecPrivate = bytesOf(argAt(a, 3));
        t.colour = colourSaid(argAt(a, 4));
        return makeCodecSession(video::videoDecodeWork(std::move(t)));
    });
    b.def("audioDecoder", 4, [](Value, std::span<const Value> a) {
        video::TrackInfo t;
        t.id = 1;
        t.kind = video::TrackKind::Audio;
        t.sampleRate = u32At(a, 1);
        t.channels = u32At(a, 2);
        t.codecPrivate = bytesOf(argAt(a, 3));
        const std::string name = ev::toUtf8(argAt(a, 0));
        if (name == "adts") return makeCodecSession(video::audioDecodeWork(video::createAdtsDecoder()));
        if (name == "mp3") return makeCodecSession(video::audioDecodeWork(video::createMp3Decoder()));
        if (name == "flac") return makeCodecSession(video::audioDecodeWork(video::createFlacDecoder(t.codecPrivate)));
        if (name == "ulaw" || name == "alaw")
            return makeCodecSession(video::audioDecodeWork(video::createG711Decoder(name == "alaw", t.sampleRate, t.channels)));
        t.codec = name == "opus" ? video::Codec::Opus : video::Codec::AAC;
        if (name.starts_with("pcm-")) {
            video::PcmFormat pcm;
            pcm.bits = name == "pcm-u8" ? 8 : name == "pcm-s16" ? 16 : name == "pcm-s24" ? 24 : 32;
            pcm.floats = name == "pcm-f32";
            pcm.offset = name == "pcm-u8";
            t.codec = video::Codec::PCM;
            t.codecPrivate = pcm.bytes();
        }
        if (t.codec == video::Codec::Opus) {
            // Opus decodes to any of its own rates, whatever it was made from.
            const uint32_t r = t.sampleRate;
            if (r != 8000 && r != 12000 && r != 16000 && r != 24000) t.sampleRate = 48000;
        }
        return makeCodecSession(video::audioDecodeWork(std::move(t)));
    });
    b.def("recorder", 1, [](Value, std::span<const Value> a) {
        const Value c = argAt(a, 0);
        if (!ev::isObject(c)) return ev::throwTypeError("needs settings");
        video::RecorderSettings s;
        s.video = boolOf(c, "video");
        s.vp8 = boolOf(c, "vp8");
        s.videoBitrate = intOf(c, "videoBitrate");
        s.audio = boolOf(c, "audio");
        s.audioBitrate = intOf(c, "audioBitrate");
        return makeCodecSession(video::recorderWork(s));
    });
    b.def("images", 1, [](Value, std::span<const Value> a) {
        CodecJob job;
        job.kind = Kind::Chunk;
        job.bytes = bytesOf(argAt(a, 0));
        const Value session = makeCodecSession(std::make_unique<ImageWork>());
        if (auto* s = sessionOf(session)) s->post(std::move(job));
        return session;
    });
    b.def("decodes", 1, [](Value, std::span<const Value> a) {
        const std::string name = ev::toUtf8(argAt(a, 0));
        const video::Codec codec = codecNamed(name);
        return ev::fromBool(codec == video::Codec::Unknown ? name == "opus" || video::isPlayableAac(name)
                                                           : video::decodesVideo(codec));
    });
    b.def("canPlay", 1, [](Value, std::span<const Value> a) { return ev::fromBool(!video::canPlayType(ev::toUtf8(argAt(a, 0))).empty()); });
    b.def("deviceLimits", 2, [](Value, std::span<const Value> a) {
        const video::DeviceLimits limits = video::deviceLimits(codecNamed(ev::toUtf8(argAt(a, 0))), i32At(a, 1));
        if (!limits.decodes) return ev::null();
        ObjectBuilder o;
        o.set("minWidth", ev::fromDouble(limits.minWidth));
        o.set("minHeight", ev::fromDouble(limits.minHeight));
        o.set("maxWidth", ev::fromDouble(limits.maxWidth));
        o.set("maxHeight", ev::fromDouble(limits.maxHeight));
        o.set("rate", ev::fromDouble(limits.pixelsPerSecond));
        return o.get();
    });
    b.def("softwareSpeed", 1, [](Value, std::span<const Value> a) {
        return ev::fromDouble(video::softwareSpeed(codecNamed(ev::toUtf8(argAt(a, 0)))));
    });
}

/// What js/media_source.js and js/media_tracks.js define, on the page and in a dedicated worker.
void adoptMediaSource() {
    for (const char* name : {"MediaSource", "MediaSourceHandle", "SourceBuffer", "SourceBufferList", "ManagedMediaSource",
                             "ManagedSourceBuffer", "BufferedChangeEvent", "AudioTrack", "AudioTrackList", "VideoTrack", "VideoTrackList"})
        adoptGlobalProperty(name);
}

}  // namespace

ev::CallResult callMediaHook(const char* name, Value arg) {
    ev::CallResult none{};
    none.value = ev::undefined();
    none.thrown = false;
    const ev::Persistent given(arg);
    const ev::Persistent hooks(ev::globalValue("__bro_media").value);
    if (!ev::isObject(hooks.get())) return none;
    const Value fn = ev::getProperty(hooks.get(), name);
    if (!ev::isFunction(fn)) return none;
    const Value now = given.get();
    return ev::call(fn, hooks.get(), std::span<const Value>(&now, 1));
}

Value makeCodecSession(std::unique_ptr<video::CodecWork> work) {
    auto held = std::make_shared<Held>();
    held->session = std::make_unique<video::CodecSession>(std::move(work));
    auto& all = sessions();
    std::erase_if(all, [](const std::weak_ptr<Held>& w) { return w.expired(); });
    all.push_back(held);
    return g_sessionClass.createInstance(std::make_unique<HeldRef>(std::move(held)));
}

void installWebCodecsModule() {
    installVideoFrameGlobal();
    g_sessionClass.install("MediaCodecSession", 0, nullptr, decorateSession, /*global=*/false);
    render::registerImageCodecs();
    ObjectBuilder b;
    addCodecHooks(b);
    const bool dedicated = onWorkerThread() && ev::globalValue("DedicatedWorkerGlobalScope").found;
    if (!onWorkerThread()) {
        addCaptureHooks(b);
        addDeviceHooks(b);
        addPlayHooks(b);
        addTextTrackHooks(b);
        addMediaControlHooks(b);
    }
    if (!onWorkerThread() || dedicated) addMediaSourceHooks(b);
    ev::registerGlobal("__bro_media", b.get());
    ev::runEntry(bro_webcodecs_data_main);
    ev::runEntry(bro_codecs_main);
    ev::runEntry(bro_image_decoder_main);
    ev::runEntry(bro_media_capabilities_main);
    if (dedicated) {
        ev::runEntry(bro_media_tracks_main);
        ev::runEntry(bro_media_source_main);
        adoptMediaSource();
    }
    if (!onWorkerThread()) adoptGlobalProperty("VideoPlaybackQuality");
    for (const char* name : {"VideoColorSpace", "EncodedVideoChunk", "EncodedAudioChunk", "AudioData", "VideoDecoder",
                             "AudioDecoder", "AudioEncoder", "ImageDecoder", "ImageTrack", "ImageTrackList", "MediaCapabilities"})
        adoptGlobalProperty(name);
}

void installMediaCaptureModule() {
    ev::runEntry(bro_media_capture_main);
    ev::runEntry(bro_media_recorder_main);
    ev::runEntry(bro_media_play_main);
    ev::runEntry(bro_media_tracks_main);
    ev::runEntry(bro_media_source_main);
    ev::runEntry(bro_media_devices_main);
    ev::runEntry(bro_webvtt_main);
    ev::runEntry(bro_text_tracks_main);
    ev::runEntry(bro_cue_display_main);
    ev::runEntry(bro_media_controls_main);
    for (const char* name : {"MediaStreamTrack", "CanvasCaptureMediaStreamTrack", "MediaStreamTrackEvent",
                             "MediaRecorder", "BlobEvent", "MediaDevices", "MediaDeviceInfo", "InputDeviceInfo", "OverconstrainedError",
                             "TextTrack", "TextTrackList", "TextTrackCue", "TextTrackCueList", "VTTCue", "VTTRegion"})
        adoptGlobalProperty(name);
    adoptMediaSource();

    static engine::Engine* s_hooked = nullptr;
    engine::Engine* eng = hostEngine();
    if (!eng || s_hooked == eng) return;
    s_hooked = eng;
    eng->addShutdownHook([] {
        shutdownMediaHooks();
        s_hooked = nullptr;
    });
}

Value makeWebCodecsVideoEncoder(Value config) {
    const ev::CallResult r = callMediaHook("videoEncoderOf", config);
    return r.thrown ? ev::throwValue(r.value) : r.value;
}

void extendMediaStream() {
    const ev::GlobalValue native = ev::globalValue("MediaStream");
    if (!native.found || !ev::isFunction(native.value)) return;
    const ev::CallResult r = callMediaHook("extendMediaStream", native.value);
    if (r.thrown) return reportBronzeError("MediaStream", r.value);
    if (ev::isFunction(r.value)) ev::registerGlobal("MediaStream", r.value);
}

void shutdownMediaHooks() {
    // The modules outlive the page: what they were waiting for is forgotten.
    for (const char* name : {"resetCodecs", "resetPlay", "resetCapture", "resetMediaSource", "resetDevices",
                             "resetTracks"})
        if (const ev::CallResult r = callMediaHook(name, ev::undefined()); r.thrown) reportBronzeError(name, r.value);
    // (The microphones first: they feed the sounds.)
    closeInputs();
    closeLiveSounds();
    closeMicrophones();
    closeSessions();
}

}  // namespace bro::bronze_host
