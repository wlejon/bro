// VideoEncoder and GifEncoder: RGBA frames in, a .webm, .mp4 or .gif file out.
//
// The engine owns both encoders (src/video/webm_encoder.h,
// src/video/gif_encoder.h). This file wraps them as bronze host globals:
// class names, method names, argument shapes, and refusals match the video
// encoder specification. An app that records itself should not have to know which
// half of the runtime is executing it.
//
// These encoders take pixels directly — a typed array, a 2D canvas, or the
// composited viewport — and own the copy. WebCodecs' VideoEncoder, which takes
// VideoFrames and gives chunks, is js/codecs.js: a config with an `output`
// callback instead of a `path` makes that one.
//
// WHY A COMPILED APP WANTS THIS AT ALL: capture is the one thing an app cannot
// do for itself. Everything else in this layer has a pure-JS fallback of some
// kind — an app could implement its own observer, its own parser, its own
// blob. It cannot implement VP9, and it cannot read the composited framebuffer
// without the engine handing it over.
//
// ---------------------------------------------------------------------------
// finish() is required to ensure complete output files.
//
// Both encoders write trailers from finish(). An encoder dropped without
// calling finish() may keep only what was flushed prior and lack final metadata.
//
// The destructor still calls finish(), because the collection case is real and
// a half-written file is worse than a closed one. But the contract this layer
// documents is: call finish(). A truncated file is the failure, and it looks
// like a bug in the encoder rather than a missing call.
// ---------------------------------------------------------------------------
//
// PATHS ARE TAKEN AS GIVEN, resolved against the engine's working directory —
// what bro's encoders and screenshot() do, and NOT what host_image.cpp does
// with `src`. The asymmetry is the right one: an input is an asset that lives
// in the app directory, so resolving it there is the only thing that could be
// meant, while an output is a file the app is choosing to write and the app
// directory is usually the last place it wants it.

#include "bronze_host/host_access.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_builder.h"  // ObjectBuilder, argAt
#include "bronze_host/host_natives.h"  // onWorkerThread

#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "render/vulkan_presenter.h"  // ReadbackFormat
#include "video/gif_encoder.h"
#include "video/webm_encoder.h"

#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// The two payloads
// ---------------------------------------------------------------------------

// Neither holds an ev::Persistent, which is what makes the destructors below
// legal: a handle finalizer runs mid-collection and may not call the embed API,
// and ~Persistent is the embed API (host_runtime.h). Everything here is plain
// host memory plus a unique_ptr into src/video.
HostClass g_videoEncoderClass;
HostClass g_gifEncoderClass;

struct HostVideoEncoder {
    std::unique_ptr<video::WebmEncoder> enc;
    int width = 0;
    int height = 0;
    int audioChannels = 0;  // 0 = the file has no audio track
    std::string codec;      // "vp9" / "av1" / "h264"; "" for a sound-only file
    std::string backend;    // what encodes the video (WebmEncoder::backend)
    std::string lastErr;
    // The last viewport frame, rendered and submitted but not yet read back
    // (Engine::captureHeld): encoded when the next frame is submitted, so
    // its readback never waits on the GPU's frame of its own.
    uint64_t heldFrame = 0;
    std::vector<uint8_t> heldPixels;  // its readback, the buffer kept frame to frame
    // HDR10: the engine's HDR output is held on (Engine::setHdrOutput) from
    // the constructor until finish(), or the encoder's end.
    bool hdr = false;
    bool holdsHdrOutput = false;

    ~HostVideoEncoder() { releaseHdrOutput(); }
    void releaseHdrOutput();
};

void holdHdrOutput(HostVideoEncoder* d) {
    engine::Engine* engine = hostEngine();
    if (!engine || d->holdsHdrOutput) return;
    d->holdsHdrOutput = true;
    if (hostContext().hdrOutputHolds++ == 0) engine->setHdrOutput(true);
}

void HostVideoEncoder::releaseHdrOutput() {
    if (!holdsHdrOutput) return;
    holdsHdrOutput = false;
    engine::Engine* engine = hostEngine();
    if (--hostContext().hdrOutputHolds == 0 && engine) engine->setHdrOutput(false);
}

// Encode the held viewport frame, if any, before whatever comes next.
bool encodeHeldFrame(HostVideoEncoder* d) {
    if (!d->heldFrame) return true;
    const uint64_t id = d->heldFrame;
    d->heldFrame = 0;
    engine::Engine* engine = hostEngine();
    if (!engine) return true;
    render::ReadbackFormat format = render::ReadbackFormat::Rgba;
    if (!engine->takeHeldCapture(id, d->heldPixels, format) || d->heldPixels.empty()) {
        d->lastErr = "addViewportFrame: pixel read failed";
        return false;
    }
    if (d->hdr && format != render::ReadbackFormat::P010) {
        d->lastErr = "addViewportFrame: an HDR frame is read back as P010, which takes an even width and height "
                     "and an opaque frame";
        return false;
    }
    const bool ok = format != render::ReadbackFormat::Rgba
                        ? d->enc->addFrameYuv(d->heldPixels.data())
                        : d->enc->addFrameRGBA(d->heldPixels.data(), d->width * 4);
    if (!ok) {
        d->lastErr = d->enc->lastError();
        return false;
    }
    return true;
}

struct HostGifEncoder {
    std::unique_ptr<video::GifEncoder> enc;
    int width = 0;
    int height = 0;
    std::string lastErr;
};

// Finishing from a finalizer is file I/O and a libvpx flush — slow for a
// collection, and worth it: the alternative is a file with no trailer. Neither
// touches a bronze value, which is the only thing a finalizer may not do.
void videoEncoderDtor(void* p) { delete static_cast<HostVideoEncoder*>(p); }
void gifEncoderDtor(void* p) { delete static_cast<HostGifEncoder*>(p); }

HostVideoEncoder* videoEncoderOf(Value v) {
    return static_cast<HostVideoEncoder*>(g_videoEncoderClass.unwrap(v));
}

HostGifEncoder* gifEncoderOf(Value v) {
    return static_cast<HostGifEncoder*>(g_gifEncoderClass.unwrap(v));
}

// ---------------------------------------------------------------------------
// Reading the config object
// ---------------------------------------------------------------------------

// Every read here ALLOCATES — embed::getProperty builds the key string — so the
// config rides in a Persistent for the whole constructor and each read goes
// through its current address. A raw Value copy of the config would be stale
// from the second property onwards, which is the failure the GC rule at the top
// of host_runtime.h exists to prevent, and it would present as a config whose
// later fields are all defaults.
struct ConfigReader {
    ev::Persistent cfg;

    explicit ConfigReader(Value v) : cfg(v) {}

    int getInt(const char* key, int dflt) {
        Value v = ev::getProperty(cfg.get(), key);
        // An absent key and an explicit undefined/null both mean "default",
        // which is what the JS binding does with the same three checks.
        if (ev::isUndefined(v) || ev::isNull(v)) return dflt;
        // An object here is a mistake (a nested config, a typo'd shape). Its
        // valueOf would answer NaN, and casting NaN to an int is undefined
        // behaviour rather than 0 — so it never reaches the cast.
        if (ev::isObject(v)) return dflt;
        const double d = ev::toDouble(v);
        if (std::isnan(d)) return dflt;
        return satCast<int>(d);
    }

    std::string getStr(const char* key) {
        Value v = ev::getProperty(cfg.get(), key);
        if (ev::isUndefined(v) || ev::isNull(v) || ev::isObject(v)) return std::string();
        return ev::toUtf8(v);
    }
};

video::WebmEncoder::Quality parseQuality(const std::string& s) {
    if (s == "realtime") return video::WebmEncoder::Quality::Realtime;
    if (s == "best") return video::WebmEncoder::Quality::Best;
    return video::WebmEncoder::Quality::Good;  // the default, and "good"
}

// ---------------------------------------------------------------------------
// The two pixel sources that are not a typed array
// ---------------------------------------------------------------------------

// WHICH ERROR a refusal is, carried out alongside the message rather than
// folded into it. The KIND is API: `catch (e) { if (e.name === 'RangeError') …
// }` is how an app tells "I sized the encoder wrong" — recoverable, resize and
// retry — from "you handed me the wrong object", and bro's JS binding draws
// exactly this line (TypeError for the wrong thing, RangeError for the wrong
// size). A layer whose whole purpose is to be the same API as that one does not
// get to answer plain Error to both.
enum class Refusal { Type, Range, Internal };

Value throwRefusal(Refusal kind, const std::string& message) {
    switch (kind) {
        case Refusal::Type: return ev::throwTypeError(message);
        case Refusal::Range: return ev::throwRangeError(message);
        case Refusal::Internal: break;
    }
    return ev::throwError(message);
}

// A 2D canvas's pixels, or an empty vector with `err` and `kind` set. Shared by
// both encoders because the refusals are the interesting part and stating them
// twice is how the two drift.
//
// The 3D/WebGL refusal matters far more here than it does in bro's JS. A
// canvas hosting a scene graph or a WebGL context ALSO carries an auxiliary
// CanvasScene for overlay compositing (draw_traversal.cpp), so `canvasScene()`
// is non-null for it and reading that surface would silently encode a blank
// overlay instead of the picture. An app draws with WebGL as a matter of course, so
// this is the path it reaches for FIRST — and the message has to name the one
// that works rather than merely refuse.
std::vector<uint8_t> canvasPixels(Value elValue, int wantW, int wantH,
                                  std::string& err, Refusal& kind) {
    kind = Refusal::Type;
    if (onWorkerThread()) {
        err = "addCanvasFrame: a Worker has no canvas elements — use addFrameRGBA()";
        return {};
    }
    dom::Element* el = hostElementOf(elValue);
    if (!el) {
        err = "addCanvasFrame: argument is not an element";
        return {};
    }
    if (el->sceneGraph() || el->webglContext() || el->webgpuContext()) {
        err = "addCanvasFrame: this canvas has a 3D scene or a WebGL or WebGPU context, not a "
              "plain 2D drawing buffer — use addViewportFrame() to capture "
              "composited scene/WebGL/WebGPU content";
        return {};
    }
    auto* cs = static_cast<canvas::CanvasScene*>(el->canvasScene());
    if (!cs) {
        err = "addCanvasFrame: this element has no 2D canvas";
        return {};
    }
    cs->flush();
    // The canvas's bitmap: its surface, or the ImageBitmap it adopted.
    if (!cs->displayImage()) {
        kind = Refusal::Internal;
        err = "addCanvasFrame: the canvas has no surface yet";
        return {};
    }
    const int w = cs->width();
    const int h = cs->height();
    if (w != wantW || h != wantH) {
        kind = Refusal::Range;
        err = "addCanvasFrame: canvas " + std::to_string(w) + "x" + std::to_string(h) +
              " does not match encoder " + std::to_string(wantW) + "x" +
              std::to_string(wantH);
        return {};
    }
    auto pixels = cs->getImageData(0, 0, w, h);
    if (pixels.empty()) {
        kind = Refusal::Internal;
        err = "addCanvasFrame: pixel read failed";
    }
    return pixels;
}

// The composited viewport — canvas layers, WebGL, and the HTML/CSS overlay —
// which is the same pixel source headless screenshot() uses.
// With `held`, the GPU readback is held (Engine::captureHeld) and its id set,
// and the pixels come back only for a frame with no GPU layers.
std::vector<uint8_t> viewportPixels(int wantW, int wantH, std::string& err,
                                    Refusal& kind, uint64_t* held = nullptr, bool video = false) {
    kind = Refusal::Internal;
    if (onWorkerThread()) {
        // The composited frame is the engine thread's; a worker reading it would race the renderer.
        kind = Refusal::Type;
        err = "addViewportFrame: a Worker has no viewport — use addFrameRGBA()";
        return {};
    }
    engine::Engine* engine = hostEngine();
    if (!engine) {
        err = "addViewportFrame: no engine";
        return {};
    }
    // Device px: viewport × render scale (the viewport itself at 1x).
    const int w = engine->framePixelWidth();
    const int h = engine->framePixelHeight();
    if (w != wantW || h != wantH) {
        kind = Refusal::Range;
        err = "addViewportFrame: viewport " + std::to_string(w) + "x" + std::to_string(h) +
              " does not match encoder " + std::to_string(wantW) + "x" +
              std::to_string(wantH);
        return {};
    }
    auto pixels = held ? engine->captureHeld(*held, video) : engine->capturePixels();
    if (pixels.empty() && !(held && *held)) err = "addViewportFrame: pixel read failed";
    return pixels;
}

// ---------------------------------------------------------------------------
// The typed-array frame path, shared by both encoders
// ---------------------------------------------------------------------------

// THE POINTER ORDER, which is the whole reason this is a function rather than
// two copies: embed::typedArrayInfo answers a pointer INTO THE MOVING HEAP that
// dies at the next allocation (embed.h states it as loudly as it deserves). So
// the stride — whose argument may be an object whose valueOf allocates — is
// converted BEFORE the pointer is taken, the view rides in a Persistent so the
// conversion cannot leave a stale Value behind, and the encode call is the very
// next thing that happens after the read. The size check between them allocates
// nothing, and the throw on failure discards the pointer rather than using it.
//
// `add` is called with (bytes, stride) and returns the encoder's own bool.
template <typename AddFn>
Value addFrameFromTypedArray(std::span<const Value> a, int width, int height,
                             const char* what, AddFn&& add) {
    Value viewV = argAt(a, 0);
    Value strideV = argAt(a, 1);
    ev::Persistent view(viewV);

    int stride = width * 4;
    if (!ev::isUndefined(strideV) && !ev::isNull(strideV) && !ev::isObject(strideV)) {
        const double d = ev::toDouble(strideV);
        if (!std::isnan(d) && d > 0) stride = satCast<int>(d);
    }
    // Each row is read as width*4 bytes from row*stride: a stride shorter
    // than a row would put the last row's tail past the stride*height bytes
    // the size check below accepts.
    if (static_cast<int64_t>(stride) < static_cast<int64_t>(width) * 4) {
        return ev::throwRangeError(std::string(what) + ": stride " + std::to_string(stride) +
                                   " is shorter than one row (" + std::to_string(width * 4) +
                                   " bytes)");
    }

    const ev::TypedArrayInfo info = ev::typedArrayInfo(view.get());
    if (!info.data) {
        return ev::throwTypeError(std::string(what) + " expects a typed array of RGBA bytes");
    }
    const size_t needed = static_cast<size_t>(stride) * static_cast<size_t>(height);
    if (info.byteLength < needed) {
        return ev::throwRangeError(std::string(what) + ": buffer holds " +
                                   std::to_string(info.byteLength) + " bytes, needs " +
                                   std::to_string(needed));
    }
    // Immediately, while `info.data` is still an address that means something.
    return ev::fromBool(add(info.data, stride));
}

// ---------------------------------------------------------------------------
// VideoEncoder
// ---------------------------------------------------------------------------

// Every member of both encoders is an accessor or a method that reads its
// RECEIVER, so the whole surface moves to the prototype and an instance owns
// nothing but its payload.
void decorateVideoEncoderProto(ObjectBuilder& b) {

    // Accessors rather than data properties for all four: framesWritten and
    // lastError change with every frame, and width/height join them so the
    // read path is one kind of thing. A closed encoder answers its last known
    // values rather than throwing — a diagnostic that throws is one an error
    // handler cannot use.
    b.accessor("width", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        return ev::fromDouble(d ? d->width : 0);
    }, nullptr);
    b.accessor("height", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        return ev::fromDouble(d ? d->height : 0);
    }, nullptr);
    b.accessor("framesWritten", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        return ev::fromDouble(d && d->enc ? d->enc->framesWritten() : 0);
    }, nullptr);
    b.accessor("lastError", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        if (!d) return ev::fromUtf8(std::string());
        return ev::fromUtf8(d->enc ? d->enc->lastError() : d->lastErr);
    }, nullptr);
    b.accessor("codec", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        return ev::fromUtf8(d ? d->codec : std::string());
    }, nullptr);
    b.accessor("hdr", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        return ev::fromBool(d && d->hdr);
    }, nullptr);
    b.accessor("backend", [](Value t, std::span<const Value>) {
        auto* d = videoEncoderOf(t);
        return ev::fromUtf8(d ? d->backend : std::string());
    }, nullptr);

    b.def("addFrameRGBA", 2, [](Value thisValue, std::span<const Value> a) {
        ev::Persistent self(thisValue);
        HostVideoEncoder* d = videoEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("VideoEncoder: the encoder is closed");
        if (d->width <= 0 || d->height <= 0) {
            // An audio-only file has no video track, and dropping frames into
            // it silently is how an app ends up with a soundtrack and no
            // picture and no idea why.
            return ev::throwError(
                "addFrameRGBA: this encoder was configured without a video track");
        }
        if (!encodeHeldFrame(d)) return ev::throwError("addFrameRGBA: encode failed: " + d->lastErr);
        return addFrameFromTypedArray(
            a, d->width, d->height, "addFrameRGBA",
            [d](const uint8_t* px, int stride) {
                const bool ok = d->enc->addFrameRGBA(px, stride);
                if (!ok) d->lastErr = d->enc->lastError();
                return ok;
            });
    });

    b.def("addCanvasFrame", 1, [](Value thisValue, std::span<const Value> a) {
        ev::Persistent self(thisValue);
        Value elValue = argAt(a, 0);
        HostVideoEncoder* d = videoEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("VideoEncoder: the encoder is closed");
        if (!encodeHeldFrame(d)) return ev::throwError("addCanvasFrame: encode failed: " + d->lastErr);
        std::string err;
        Refusal kind = Refusal::Internal;
        // Host memory, so nothing below is racing the collector.
        std::vector<uint8_t> px = canvasPixels(elValue, d->width, d->height, err, kind);
        if (px.empty()) return throwRefusal(kind, err);
        if (!d->enc->addFrameRGBA(px.data(), d->width * 4)) {
            d->lastErr = d->enc->lastError();
            return ev::throwError("addCanvasFrame: encode failed: " + d->lastErr);
        }
        return ev::fromBool(true);
    });

    b.def("addViewportFrame", 0, [](Value thisValue, std::span<const Value>) {
        ev::Persistent self(thisValue);
        HostVideoEncoder* d = videoEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("VideoEncoder: the encoder is closed");
        std::string err;
        Refusal kind = Refusal::Internal;
        // This frame is submitted and held; the one before it, finished on
        // the GPU by now or soon, is read back and encoded while it renders.
        uint64_t held = 0;
        std::vector<uint8_t> px = viewportPixels(d->width, d->height, err, kind, &held, d->enc->takesYuv());
        if (px.empty() && !held) return throwRefusal(kind, err);
        if (!encodeHeldFrame(d)) {
            if (held) hostEngine()->dropHeldCapture(held);
            return ev::throwError("addViewportFrame: encode failed: " + d->lastErr);
        }
        if (held) {
            d->heldFrame = held;
            return ev::fromBool(true);
        }
        if (!d->enc->addFrameRGBA(px.data(), d->width * 4)) {
            d->lastErr = d->enc->lastError();
            return ev::throwError("addViewportFrame: encode failed: " + d->lastErr);
        }
        return ev::fromBool(true);
    });

    b.def("addAudioFramesPCM", 1, [](Value thisValue, std::span<const Value> a) {
        ev::Persistent self(thisValue);
        Value pcmV = argAt(a, 0);
        ev::Persistent pcm(pcmV);
        HostVideoEncoder* d = videoEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("VideoEncoder: the encoder is closed");
        if (d->audioChannels <= 0) {
            return ev::throwError(
                "addAudioFramesPCM: this encoder was configured without an audio track "
                "(set audioSampleRate)");
        }
        const ev::TypedArrayInfo info = ev::typedArrayInfo(pcm.get());
        // The element kind is checked rather than just the byte length: a
        // Uint8Array of the right size would otherwise be read as garbage
        // floats and encoded as noise, which is a bug you hear and cannot see.
        if (!info.data || info.elementKind != ev::elements::Float32) {
            return ev::throwTypeError("addAudioFramesPCM expects a Float32Array");
        }
        const int total = static_cast<int>(info.elementCount);
        if (total % d->audioChannels != 0) {
            return ev::throwRangeError("addAudioFramesPCM: " + std::to_string(total) +
                                       " samples is not a multiple of " +
                                       std::to_string(d->audioChannels) + " channels");
        }
        const bool ok = d->enc->addAudioFramesPCM(reinterpret_cast<const float*>(info.data),
                                                  total / d->audioChannels);
        if (!ok) d->lastErr = d->enc->lastError();
        return ev::fromBool(ok);
    });

    b.def("finish", 0, [](Value thisValue, std::span<const Value>) {
        ev::Persistent self(thisValue);
        HostVideoEncoder* d = videoEncoderOf(self.get());
        if (!d) return ev::throwError("VideoEncoder: not an encoder");
        // Idempotent, so a cleanup path that runs twice is not an error.
        if (!d->enc) return ev::fromBool(true);
        const bool held = encodeHeldFrame(d);
        d->releaseHdrOutput();
        if (!held) return ev::fromBool(false);
        const bool ok = d->enc->finish();
        if (!ok) d->lastErr = d->enc->lastError();
        return ev::fromBool(ok);
    });
}

Value makeVideoEncoderValue(HostVideoEncoder* payload) {
    return g_videoEncoderClass.make(payload, videoEncoderDtor);
}

Value videoEncoderCtor(Value, std::span<const Value> a) {
    Value cfgV = argAt(a, 0);
    if (!ev::isObject(cfgV)) {
        return ev::throwTypeError("VideoEncoder requires a config object");
    }
    ConfigReader r(cfgV);

    const std::string path = r.getStr("path");
    if (path.empty()) {
        // With an `output` callback it is WebCodecs' (js/codecs.js).
        if (const Value codec = makeWebCodecsVideoEncoder(r.cfg.get()); ev::isObject(codec)) return codec;
        return ev::throwTypeError("VideoEncoder: `path`, or an `output` callback, is required");
    }
    requirePathAccess(path, true);  // the host's gate, before the file is made

    video::WebmEncoder::Config cfg;
    cfg.width = r.getInt("width", 0);
    cfg.height = r.getInt("height", 0);
    cfg.fpsNum = r.getInt("fps", 30);
    cfg.fpsDen = r.getInt("fpsDen", 1);
    cfg.targetBitrateKbps = r.getInt("bitrateKbps", 0);
    cfg.keyframeIntervalSec = r.getInt("keyframeIntervalSec", 2);
    cfg.threads = r.getInt("threads", 0);
    cfg.rotationDegrees = r.getInt("rotation", 0);
    cfg.quality = parseQuality(r.getStr("quality"));
    cfg.audioSampleRate = r.getInt("audioSampleRate", 0);
    cfg.audioChannels = r.getInt("audioChannels", 2);
    const std::string codec = r.getStr("codec");
    if (codec.empty() || codec == "vp9") cfg.codec = video::WebmEncoder::Codec::VP9;
    else if (codec == "av1") cfg.codec = video::WebmEncoder::Codec::AV1;
    else if (codec == "h264") cfg.codec = video::WebmEncoder::Codec::H264;
    else return ev::throwTypeError("VideoEncoder: `codec` must be 'vp9', 'av1' or 'h264', not '" + codec + "'");
    const std::string sound = r.getStr("audioCodec");
    if (sound == "aac" || (sound.empty() && codec == "h264")) cfg.sound = video::WebmEncoder::Sound::AAC;
    else if (!sound.empty() && sound != "opus") return ev::throwTypeError("VideoEncoder: `audioCodec` must be 'opus' or 'aac', not '" + sound + "'");
    cfg.audioBitrateKbps = r.getInt("audioBitrateKbps", cfg.sound == video::WebmEncoder::Sound::AAC ? 80 * cfg.audioChannels : 96);
    const auto flag = [&r](const char* name, bool unsaid) {
        const Value v = ev::getProperty(r.cfg.get(), name);
        return ev::isUndefined(v) || ev::isNull(v) ? unsaid : ev::toBool(v);
    };
    cfg.hdr = flag("hdr", false);
    cfg.fragmented = flag("fragmented", false);
    cfg.fastStart = flag("faststart", true);
    if (cfg.hdr && onWorkerThread())
        return ev::throwTypeError("VideoEncoder: `hdr` records the viewport, which a Worker has not");

    std::string err;
    auto enc = video::WebmEncoder::create(path, cfg, &err);
    if (!enc) return ev::throwError("VideoEncoder: could not open " + path + ": " + err);

    auto* d = new HostVideoEncoder();
    d->backend = enc->backend();
    d->codec = d->backend.empty() ? "" : (codec.empty() ? "vp9" : codec);
    d->enc = std::move(enc);
    d->width = cfg.width;
    d->height = cfg.height;
    d->audioChannels = cfg.audioSampleRate > 0 ? cfg.audioChannels : 0;
    d->hdr = cfg.hdr;
    if (d->hdr) holdHdrOutput(d);
    return makeVideoEncoderValue(d);
}

// ---------------------------------------------------------------------------
// GifEncoder
// ---------------------------------------------------------------------------

void decorateGifEncoderProto(ObjectBuilder& b) {

    b.accessor("width", [](Value t, std::span<const Value>) {
        auto* d = gifEncoderOf(t);
        return ev::fromDouble(d ? d->width : 0);
    }, nullptr);
    b.accessor("height", [](Value t, std::span<const Value>) {
        auto* d = gifEncoderOf(t);
        return ev::fromDouble(d ? d->height : 0);
    }, nullptr);
    b.accessor("framesWritten", [](Value t, std::span<const Value>) {
        auto* d = gifEncoderOf(t);
        return ev::fromDouble(d && d->enc ? d->enc->framesWritten() : 0);
    }, nullptr);
    b.accessor("lastError", [](Value t, std::span<const Value>) {
        auto* d = gifEncoderOf(t);
        if (!d) return ev::fromUtf8(std::string());
        return ev::fromUtf8(d->enc ? d->enc->lastError() : d->lastErr);
    }, nullptr);

    b.def("addFrameRGBA", 2, [](Value thisValue, std::span<const Value> a) {
        ev::Persistent self(thisValue);
        HostGifEncoder* d = gifEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("GifEncoder: the encoder is closed");
        return addFrameFromTypedArray(
            a, d->width, d->height, "addFrameRGBA",
            [d](const uint8_t* px, int stride) {
                const bool ok = d->enc->addFrameRGBA(px, stride);
                if (!ok) d->lastErr = d->enc->lastError();
                return ok;
            });
    });

    b.def("addCanvasFrame", 1, [](Value thisValue, std::span<const Value> a) {
        ev::Persistent self(thisValue);
        Value elValue = argAt(a, 0);
        HostGifEncoder* d = gifEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("GifEncoder: the encoder is closed");
        std::string err;
        Refusal kind = Refusal::Internal;
        std::vector<uint8_t> px = canvasPixels(elValue, d->width, d->height, err, kind);
        if (px.empty()) return throwRefusal(kind, err);
        if (!d->enc->addFrameRGBA(px.data(), d->width * 4)) {
            d->lastErr = d->enc->lastError();
            return ev::throwError("addCanvasFrame: encode failed: " + d->lastErr);
        }
        return ev::fromBool(true);
    });

    // The same viewport capture VideoEncoder has. bro's JS GifEncoder does not
    // have it — it was added there in the same change as this file, because a
    // compiled app's picture is usually WebGL and addCanvasFrame refuses a
    // WebGL canvas by design. Without this, "record this to a GIF" is a request
    // this layer would have to answer with "only as WebM".
    b.def("addViewportFrame", 0, [](Value thisValue, std::span<const Value>) {
        ev::Persistent self(thisValue);
        HostGifEncoder* d = gifEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("GifEncoder: the encoder is closed");
        std::string err;
        Refusal kind = Refusal::Internal;
        std::vector<uint8_t> px = viewportPixels(d->width, d->height, err, kind);
        if (px.empty()) return throwRefusal(kind, err);
        if (!d->enc->addFrameRGBA(px.data(), d->width * 4)) {
            d->lastErr = d->enc->lastError();
            return ev::throwError("addViewportFrame: encode failed: " + d->lastErr);
        }
        return ev::fromBool(true);
    });

    b.def("setNextFrameDelayCs", 1, [](Value thisValue, std::span<const Value> a) {
        ev::Persistent self(thisValue);
        Value delayV = argAt(a, 0);
        HostGifEncoder* d = gifEncoderOf(self.get());
        if (!d || !d->enc) return ev::throwError("GifEncoder: the encoder is closed");
        if (ev::isObject(delayV)) return ev::undefined();
        const double ms = ev::toDouble(delayV);
        if (!std::isnan(ms)) d->enc->setNextFrameDelayCs(static_cast<int>(ms));
        return ev::undefined();
    });

    b.def("finish", 0, [](Value thisValue, std::span<const Value>) {
        ev::Persistent self(thisValue);
        HostGifEncoder* d = gifEncoderOf(self.get());
        if (!d) return ev::throwError("GifEncoder: not an encoder");
        if (!d->enc) return ev::fromBool(true);
        const bool ok = d->enc->finish();
        if (!ok) d->lastErr = d->enc->lastError();
        return ev::fromBool(ok);
    });
}

Value makeGifEncoderValue(HostGifEncoder* payload) {
    return g_gifEncoderClass.make(payload, gifEncoderDtor);
}

Value gifEncoderCtor(Value, std::span<const Value> a) {
    Value cfgV = argAt(a, 0);
    if (!ev::isObject(cfgV)) return ev::throwTypeError("GifEncoder requires a config object");
    ConfigReader r(cfgV);

    const std::string path = r.getStr("path");
    if (path.empty()) return ev::throwTypeError("GifEncoder: `path` is required");
    requirePathAccess(path, true);  // the host's gate, before the file is made

    video::GifEncoder::Config cfg;
    cfg.width = r.getInt("width", 0);
    cfg.height = r.getInt("height", 0);
    // fps wins over delayCs when both are set, as it does in bro's JS: the two
    // say the same thing and fps is the one an app is more likely to mean.
    const int fps = r.getInt("fps", 0);
    if (fps > 0) {
        cfg.delayCs = static_cast<int>(100.0 / fps + 0.5);
        if (cfg.delayCs < 1) cfg.delayCs = 1;
    } else {
        cfg.delayCs = r.getInt("delayCs", 4);
    }
    cfg.loopCount = r.getInt("loopCount", 0);
    cfg.paletteBits = r.getInt("paletteBits", 8);

    std::string err;
    auto enc = video::GifEncoder::create(path, cfg, &err);
    if (!enc) return ev::throwError("GifEncoder: could not open " + path + ": " + err);

    auto* d = new HostGifEncoder();
    d->enc = std::move(enc);
    d->width = cfg.width;
    d->height = cfg.height;
    return makeGifEncoderValue(d);
}

}  // namespace

void installVideoGlobals() {
    // Reached through bronze_construct, which builds an instance, runs the body
    // with it as the receiver and then REPLACES it with whatever the body
    // returns — so the program gets the object built above and
    // `VideoEncoder(cfg)` without `new` does the same thing. The returned
    // handle is born on the prototype, so `enc instanceof VideoEncoder` is
    // true. host_image.cpp carries the full reasoning.
    g_videoEncoderClass.install("VideoEncoder", 1, videoEncoderCtor,
                                decorateVideoEncoderProto);
    g_gifEncoderClass.install("GifEncoder", 1, gifEncoderCtor,
                              decorateGifEncoderProto);
}

}  // namespace bro::bronze_host
