// What js/media_capture.js captures through `__bro_media`:
//   canvasFrame(canvas, seen, time)  [VideoFrame, what it showed], or null while that is `seen`
//   mediaFrame(element, seen, time)  the same of a <video>'s picture
//   mediaTracks(element)             {video, audio}, or null before its metadata is there
//   mediaSound(element)              a session that reads its file's sound, or null
//   openMicrophone() -> id, readMicrophone(id) -> mono samples at 48 kHz since the last time (null when it
//                                    was taken back), closeMicrophone(id)
//   onFrame(fn)                      called once a frame, after the page has drawn; null: no more

#include "bronze_host/host_canvas_source.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "bronze_host/webgpu_bindings.h"
#include "broaudio/engine.h"
#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "layout/el_video.h"
#include "scene/scene_graph.h"
#include "util/media_file.h"
#include "video/codec_works.h"
#include "video/video_pipeline.h"
#include "webgl/webgl2_context.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using video::Picture;
using video::PictureRef;

PerCompartment& frameSlot() {
    static PerCompartment slot;
    return slot;
}

/// Mono samples from the audio thread to the page's: one writes, one reads.
struct MicRing {
    static constexpr size_t kSize = 48000 * 4;
    std::vector<float> samples = std::vector<float>(kSize);
    std::atomic<uint64_t> written{0}, read{0};
    std::atomic<bool> revoked{false};

    void put(const float* from, int n) {
        const uint64_t w = written.load(std::memory_order_relaxed);
        const uint64_t room = kSize - (w - read.load(std::memory_order_acquire));
        const uint64_t count = std::min<uint64_t>(room, static_cast<uint64_t>(std::max(n, 0)));
        for (uint64_t i = 0; i < count; ++i) samples[(w + i) % kSize] = from[i];
        written.store(w + count, std::memory_order_release);
    }
    std::vector<float> take() {
        const uint64_t r = read.load(std::memory_order_relaxed), w = written.load(std::memory_order_acquire);
        std::vector<float> out(static_cast<size_t>(w - r));
        for (size_t i = 0; i < out.size(); ++i) out[i] = samples[(r + i) % kSize];
        read.store(w, std::memory_order_release);
        return out;
    }
};

struct Microphone {
    broaudio::MicTapId tap = broaudio::kInvalidMicTapId;
    std::shared_ptr<MicRing> ring;
};

std::map<int, Microphone>& microphones() {
    static auto* all = new std::map<int, Microphone>();   // emptied by closeMicrophones
    return *all;
}

void closeMicrophone(int id) {
    const auto it = microphones().find(id);
    if (it == microphones().end()) return;
    const Microphone mic = it->second;
    microphones().erase(it);
    engine::Engine* eng = hostEngine();
    broaudio::Engine* audio = eng ? eng->existingAudioEngine() : nullptr;
    if (audio && !mic.ring->revoked.load(std::memory_order_acquire)) audio->removeMicTap(mic.tap);
}

int openMicrophone() {
    static int s_next = 1;
    engine::Engine* eng = hostEngine();
    broaudio::Engine* audio = eng ? eng->audioEngine() : nullptr;
    if (!audio) return 0;
    Microphone mic;
    mic.ring = std::make_shared<MicRing>();
    broaudio::MicTapConfig config;
    config.targetRate = 48000;
    config.onRevoked = [ring = mic.ring](const std::string&) { ring->revoked.store(true, std::memory_order_release); };
    mic.tap = audio->addMicTap(config, [ring = mic.ring](const float* samples, int n) { ring->put(samples, n); });
    if (mic.tap == broaudio::kInvalidMicTapId) return 0;
    const int id = s_next++;
    microphones().emplace(id, std::move(mic));
    return id;
}

Value frameAndSeen(PictureRef picture, double time, double seen) {
    const ev::Persistent frame(makeVideoFrame(std::move(picture), satCast<int64_t>(time), std::nullopt));
    return hostArrayOf(2, [&](size_t i) { return i == 0 ? frame.get() : ev::fromDouble(seen); });
}

PictureRef rgbaOf(const uint8_t* px, int w, int h) {
    if (!px || w <= 0 || h <= 0) return nullptr;
    auto p = std::make_shared<Picture>();
    p->width = w;
    p->height = h;
    p->bytes.assign(px, px + static_cast<size_t>(w) * h * 4);
    return p;
}

Value canvasFrame(dom::Element* el, double seen, double time) {
    // A WebGL canvas does not say whether it was drawn on: every look at it is a new one (0).
    if (auto* gl = static_cast<webgl::WebGL2RenderingContext*>(el->webglContext())) {
        std::vector<uint8_t> px;
        const int w = gl->canvasWidth(), h = gl->canvasHeight();
        if (w <= 0 || h <= 0 || !gl->readCanvasStraight(px) || px.size() < static_cast<size_t>(w) * h * 4) return ev::null();
        auto p = std::make_shared<Picture>();
        p->width = w;
        p->height = h;
        p->bytes = std::move(px);
        return frameAndSeen(std::move(p), time, 0);
    }
    if (el->webgpuContext()) {
        auto p = std::make_shared<Picture>();
        if (!readWebGPUCanvas(el, p->bytes, p->width, p->height)) return ev::null();
        return frameAndSeen(std::move(p), time, 0);
    }
    if (auto* graph = static_cast<scene::SceneGraph*>(el->sceneGraph())) {
        // The number of the frame drawn of it last (0: none yet, and reading draws one).
        const auto drawn = [graph] { return static_cast<double>(graph->renderer().renderSerial()); };
        if (drawn() != 0 && drawn() == seen) return ev::null();
        auto p = std::make_shared<Picture>();
        if (!readSceneCanvas(el, p->bytes, p->width, p->height)) return ev::null();
        return frameAndSeen(std::move(p), time, drawn());
    }
    if (auto* scene = static_cast<canvas::CanvasScene*>(el->canvasScene())) {
        const gfx::ImageRef shown = scene->snapshotImage();
        if (!shown) return ev::null();
        // The ids are 64 bits; a number tells 52 of them apart.
        const double id = static_cast<double>(shown->id() & ((uint64_t{1} << 52) - 1));
        if (id == seen) return ev::null();
        const int w = scene->width(), h = scene->height();
        PictureRef p = rgbaOf(scene->snapshotPixels(w, h), w, h);
        return p ? frameAndSeen(std::move(p), time, id) : ev::null();
    }
    // Nothing has asked for a context: transparent, at the canvas's own size (-2).
    if (seen == -2) return ev::null();
    const auto size = [el](const char* name, int otherwise) {
        const std::string& v = el->getAttribute(name);
        return v.empty() ? otherwise : std::atoi(v.c_str());
    };
    const int w = size("width", 300), h = size("height", 150);
    if (w <= 0 || h <= 0 || !rgbaBufferFits(w, h)) return ev::null();
    auto p = std::make_shared<Picture>();
    p->width = w;
    p->height = h;
    p->bytes.assign(static_cast<size_t>(w) * h * 4, 0);
    return frameAndSeen(std::move(p), time, -2);
}

Value mediaFrame(layout::ElVideo* v, double seen, double time) {
    video::VideoPipeline* pipeline = v->pipeline();
    if (!pipeline || !pipeline->hasVideo()) return ev::null();
    PictureRef p;
    double at = 0;
    {
        const auto lock = pipeline->lockCaller();
        at = static_cast<double>(pipeline->currentPts());
        if (at == seen) return ev::null();
        const auto& planes = pipeline->currentI420();
        const util::YuvColour colour = pipeline->currentColour();
        const int w = pipeline->frameWidth(), h = pipeline->frameHeight();
        if (planes && w > 0 && h > 0 && colour.depth == 8 && colour.transfer == util::YuvColour::Transfer::Sdr &&
            planes->size() == video::pictureBytes(video::PictureFormat::I420, w, h)) {
            auto same = std::make_shared<Picture>();
            same->format = video::PictureFormat::I420;
            same->width = w;
            same->height = h;
            same->colour = colour;
            same->bytes = *planes;
            p = std::move(same);
        } else {
            int rw = 0, rh = 0;
            const uint8_t* px = v->currentFrameRgba(&rw, &rh);
            p = rgbaOf(px, rw, rh);
        }
    }
    return p ? frameAndSeen(std::move(p), time, at) : ev::null();
}

layout::ElVideo* mediaOf(Value v) {
    dom::Element* el = hostElementOf(v);
    return el ? el->videoControl() : nullptr;
}

}  // namespace

void closeMicrophones() {
    while (!microphones().empty()) closeMicrophone(microphones().begin()->first);
}

void addCaptureHooks(ObjectBuilder& b) {
    b.def("canvasFrame", 3, [](Value, std::span<const Value> a) {
        dom::Element* el = hostElementOf(argAt(a, 0));
        if (!el || !isCanvasTag(el->tagName())) return ev::throwTypeError("captureStream: this is not a canvas");
        return canvasFrame(el, numAt(a, 1), numAt(a, 2));
    });
    b.def("mediaFrame", 3, [](Value, std::span<const Value> a) {
        layout::ElVideo* v = mediaOf(argAt(a, 0));
        return v ? mediaFrame(v, numAt(a, 1), numAt(a, 2)) : ev::null();
    });
    b.def("mediaTracks", 1, [](Value, std::span<const Value> a) {
        layout::ElVideo* v = mediaOf(argAt(a, 0));
        if (!v || !v->pipeline()) return ev::null();
        ObjectBuilder o;
        o.set("video", ev::fromBool(v->pipeline()->hasVideo()));
        o.set("audio", ev::fromBool(v->pipeline()->audioDecoder() != nullptr));
        return o.get();
    });
    b.def("mediaSound", 1, [](Value, std::span<const Value> a) {
        layout::ElVideo* v = mediaOf(argAt(a, 0));
        if (!v || !v->pipeline() || !v->pipeline()->audioDecoder()) return ev::null();
        const std::shared_ptr<util::MediaFile> file = util::mediaFileOf(v->currentSrc());
        if (!file || file->path.empty()) return ev::null();
        return makeCodecSession(video::fileSoundWork(file->path, file));
    });
    b.def("openMicrophone", 0, [](Value, std::span<const Value>) { return ev::fromDouble(openMicrophone()); });
    b.def("readMicrophone", 1, [](Value, std::span<const Value> a) {
        const auto it = microphones().find(satCast<int>(numAt(a, 0)));
        if (it == microphones().end() || it->second.ring->revoked.load(std::memory_order_acquire)) return ev::null();
        return makeFloat32Array(it->second.ring->take());
    });
    b.def("closeMicrophone", 1, [](Value, std::span<const Value> a) {
        closeMicrophone(satCast<int>(numAt(a, 0)));
        return ev::undefined();
    });
    b.def("onFrame", 1, [](Value, std::span<const Value> a) {
        static engine::Engine* s_pumping = nullptr;
        engine::Engine* eng = hostEngine();
        if (eng && s_pumping != eng) {
            s_pumping = eng;
            eng->addFramePump([] {
                frameSlot().forEachFunction([](Value fn) {
                    const ev::CallResult r = ev::call(fn, ev::undefined(), {});
                    if (r.thrown) reportBronzeError("captureStream", r.value);
                });
                if (ev::microtasksPending()) ev::drainMicrotasks();
            });
            eng->addShutdownHook([] {
                frameSlot().drop(0);
                s_pumping = nullptr;
            });
        }
        frameSlot().set(argAt(a, 0));
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
