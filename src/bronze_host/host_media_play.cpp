// What js/media_play.js plays a MediaStream with, on `__bro_media`:
//   playBegin(element), playEnd(element)    srcObject is set, and taken away
//   playGiven(element, url)                 srcObject is what that blob: URL names here; "" takes it away
//   playState(element)                0: it shows no stream (any more), 1: paused, 2: playing
//   playTime(element, seconds, known, video, over)
//                                           how far it is, whether it has had a track, has one with
//                                           pictures now, and has none left
//   playShow(element, frame)                a VideoFrame; null for no picture
//   pictureCounts(element) -> [shown, dropped]   of any media element
//   playSound(element, lead, least)          a sound that is made as it comes (layout/live_sound.h), at the
//                                           element's volume, or for a graph (null); null without audio.
//                                           It has put(samples, channels, rate), enable(on), follow(output)
//                                           and close()
//   playOutput()                            what a graph's source node writes its level to

#include "bronze_host/host_element_video.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "broaudio/engine.h"
#include "broaudio/media_element_output.h"
#include "engine/engine.h"
#include "layout/el_video.h"
#include "layout/live_sound.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using layout::LiveSound;
using SoundRef = std::shared_ptr<LiveSound>;
using OutputRef = std::shared_ptr<broaudio::MediaElementOutput>;

HostClass g_soundClass, g_outputClass;

std::vector<std::weak_ptr<LiveSound>>& liveSounds() {
    static auto* all = new std::vector<std::weak_ptr<LiveSound>>();   // closed by closeLiveSounds
    return *all;
}

layout::ElVideo::Live* liveOf(Value element) {
    layout::ElVideo* v = mediaControlOf(element, false);
    return v ? v->live() : nullptr;
}

void decorateSound(ObjectBuilder& b) {
    b.def("put", 3, [](Value t, std::span<const Value> a) {
        const SoundRef sound = liveSoundOf(t);
        const int channels = satCast<int>(numAt(a, 1)), rate = satCast<int>(numAt(a, 2));
        const auto info = ev::typedArrayInfo(argAt(a, 0));
        if (!info || info.elementKind != bronze::ElementKind::Float32) return ev::throwTypeError("needs a Float32Array");
        if (sound && channels > 0) {
            const size_t frames = info.byteLength / sizeof(float) / static_cast<size_t>(channels);
            sound->put(reinterpret_cast<const float*>(info.data), frames, channels, rate);
        }
        return ev::undefined();
    });
    b.def("enable", 1, [](Value t, std::span<const Value> a) {
        if (const SoundRef sound = liveSoundOf(t)) sound->setEnabled(boolAt(a, 0));
        return ev::undefined();
    });
    b.def("follow", 1, [](Value t, std::span<const Value> a) {
        const SoundRef sound = liveSoundOf(t);
        const auto* out = static_cast<OutputRef*>(g_outputClass.unwrap(argAt(a, 0)));
        if (sound && out) {
            sound->setLevel((*out)->gain, (*out)->pan, (*out)->bus);
            sound->tick();
        }
        return ev::undefined();
    });
    b.def("close", 0, [](Value t, std::span<const Value>) {
        if (const SoundRef sound = liveSoundOf(t)) sound->close();
        return ev::undefined();
    });
}

}  // namespace

std::shared_ptr<layout::LiveSound> liveSoundOf(Value v) {
    auto* held = static_cast<SoundRef*>(g_soundClass.unwrap(v));
    return held ? *held : nullptr;
}

std::shared_ptr<broaudio::MediaElementOutput> mediaStreamOutputOf(Value stream) {
    const ev::CallResult r = callMediaHook("graphSound", stream);
    if (r.thrown) {
        reportBronzeError("createMediaStreamSource", r.value);
        return nullptr;
    }
    auto* out = static_cast<OutputRef*>(g_outputClass.unwrap(r.value));
    return out ? *out : nullptr;
}

void closeLiveSounds() {
    for (const auto& weak : std::exchange(liveSounds(), {}))
        if (const SoundRef sound = weak.lock()) sound->close();
}

void addPlayHooks(ObjectBuilder& b) {
    g_soundClass.install("LiveSound", 0, nullptr, decorateSound, /*global=*/false);
    g_outputClass.install("LiveSoundOutput", 0, nullptr, nullptr, /*global=*/false);

    b.def("playBegin", 1, [](Value, std::span<const Value> a) {
        layout::ElVideo* v = mediaControlOf(argAt(a, 0), true);
        if (!v) return ev::throwTypeError("srcObject: needs an <audio> or <video> element");
        v->beginLive();
        return ev::undefined();
    });
    b.def("playEnd", 1, [](Value, std::span<const Value> a) {
        if (layout::ElVideo* v = mediaControlOf(argAt(a, 0), false)) v->endLive();
        return ev::undefined();
    });
    b.def("playGiven", 2, [](Value, std::span<const Value> a) {
        const std::string url = ev::toUtf8(argAt(a, 1));
        layout::ElVideo* v = mediaControlOf(argAt(a, 0), true);
        if (!v) return ev::throwTypeError("srcObject: needs an <audio> or <video> element");
        v->setGiven(url);
        return ev::undefined();
    });
    b.def("playState", 1,[](Value, std::span<const Value> a) {
        const auto* live = liveOf(argAt(a, 0));
        return ev::fromDouble(!live ? 0 : live->playing ? 2 : 1);
    });
    b.def("playTime", 5, [](Value, std::span<const Value> a) {
        if (auto* live = liveOf(argAt(a, 0))) {
            live->time = numAt(a, 1);
            live->known = boolAt(a, 2);
            live->video = boolAt(a, 3);
            live->over = boolAt(a, 4);
        }
        return ev::undefined();
    });
    b.def("playShow", 2, [](Value, std::span<const Value> a) {
        const HostVideoFrame* f = hostVideoFrameOf(argAt(a, 1));
        layout::ElVideo* v = mediaControlOf(argAt(a, 0), false);
        if (v && f && f->picture) v->showLive(f->upright());
        else if (v && ev::isNull(argAt(a, 1))) v->hideLive();
        return ev::undefined();
    });
    b.def("pictureCounts", 1, [](Value, std::span<const Value> a) {
        const layout::ElVideo* v = mediaControlOf(argAt(a, 0), false);
        const auto counts = v ? v->pictureCounts() : std::pair<uint64_t, uint64_t>{0, 0};
        ArrayBuilder out;
        out.push(ev::fromDouble(static_cast<double>(counts.first)));
        out.push(ev::fromDouble(static_cast<double>(counts.second)));
        return out.get();
    });
    b.def("playSound", 3, [](Value, std::span<const Value> a) {
        engine::Engine* eng = hostEngine();
        broaudio::Engine* audio = eng ? eng->audioEngine() : nullptr;
        if (!audio) return ev::null();
        auto* live = liveOf(argAt(a, 0));
        auto sound = std::make_shared<LiveSound>(*audio, std::clamp(numAt(a, 1), 0.01, 0.5), std::clamp(numAt(a, 2), 0.004, 0.5));
        auto& all = liveSounds();
        std::erase_if(all, [](const std::weak_ptr<LiveSound>& w) { return w.expired(); });
        all.push_back(sound);
        if (live) live->sounds.push_back(sound);
        return g_soundClass.createInstance(std::make_unique<SoundRef>(std::move(sound)));
    });
    b.def("playOutput", 0, [](Value, std::span<const Value>) {
        return g_outputClass.createInstance(std::make_unique<OutputRef>(std::make_shared<broaudio::MediaElementOutput>()));
    });
}

}  // namespace bro::bronze_host
