// Captions (engine/captions.h): the app's side on `bro.audio` (caption,
// endCaption, captionsWanted) and the captions overlay's on `__bro.captions`
// (state: the lines showing and the sound indicators).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "engine/engine.h"
#include "engine/settings.h"

#include <cmath>
#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

constexpr double kRadToDeg = 57.29577951308232;

// bro.audio.caption(text, {speaker, sound, position, duration}) -> id
Value captionFn(Value, std::span<const Value> a)
{
    auto* eng = hostEngine();
    if (!eng || a.empty()) return ev::fromDouble(0);
    const std::string text = ev::toUtf8(a[0]);
    if (text.empty()) return ev::fromDouble(0);
    std::string speaker;
    bool sound = false;
    double duration = 0.0;
    float pos[3] = {0, 0, 0};
    bool placed = false;
    if (a.size() > 1 && ev::isObject(a[1])) {
        ev::Persistent o(a[1]);
        if (Value v = ev::getProperty(o.get(), "speaker"); ev::isString(v)) speaker = ev::toUtf8(v);
        if (Value v = ev::getProperty(o.get(), "sound"); ev::isBool(v)) sound = ev::toBool(v);
        if (Value v = ev::getProperty(o.get(), "duration"); ev::isNumber(v)) duration = ev::toDouble(v);
        if (Value v = ev::getProperty(o.get(), "position"); ev::isObject(v)) {
            placed = true;
            for (uint32_t i = 0; i < 3; ++i) {
                const Value c = ev::getElement(v, i);
                if (!ev::isNumber(c)) { placed = false; break; }
                pos[i] = static_cast<float>(ev::toDouble(c));
            }
        }
    }
    const uint64_t id = eng->captions().add(text, speaker, sound, placed ? pos : nullptr, duration, eng->clock().now());
    return ev::fromDouble(static_cast<double>(id));
}

Value endCaptionFn(Value, std::span<const Value> a)
{
    auto* eng = hostEngine();
    if (eng && !a.empty() && ev::isNumber(a[0])) eng->captions().remove(static_cast<uint64_t>(ev::toDouble(a[0])));
    return ev::undefined();
}

bool captionsWanted()
{
    auto* eng = hostEngine();
    return eng && eng->settings() && eng->settings()->getString("captions.show") == "true";
}

void setDirection(ev::ObjectBuilder& o, const engine::HeardDirection& d)
{
    o.set("yaw", std::round(d.yaw * kRadToDeg * 10.0) / 10.0);
    o.set("pitch", std::round(d.pitch * kRadToDeg * 10.0) / 10.0);
    o.set("distance", std::round(d.distance * 100.0) / 100.0);
}

// __bro.captions.state() -> {generation, lines: [{id, text, speaker, sound,
// placed, yaw, pitch, distance}], indicators: [{yaw, pitch, distance, level, label}]}
Value captionsStateFn(Value, std::span<const Value>)
{
    ev::ObjectBuilder out;
    ev::ArrayBuilder lines, inds;
    if (auto* eng = hostEngine()) {
        engine::WorldAudio* world = eng->existingWorldAudio();
        const double now = eng->clock().now();
        for (const auto& s : eng->captions().lines(now, world)) {
            ev::ObjectBuilder o;
            o.set("id", static_cast<double>(s.line->id));
            o.set("text", s.line->text);
            o.set("speaker", s.line->speaker);
            o.set("sound", s.line->sound);
            o.set("placed", s.placed);
            if (s.placed) setDirection(o, s.dir);
            lines.push(o.build());
        }
        for (const auto& ind : eng->captions().indicators(now, world)) {
            ev::ObjectBuilder o;
            setDirection(o, ind.dir);
            o.set("level", std::round(ind.level * 100.0) / 100.0);
            o.set("label", ind.label);
            inds.push(o.build());
        }
        out.set("generation", static_cast<double>(eng->captions().generation()));
    }
    out.set("lines", lines.build());
    out.set("indicators", inds.build());
    return out.build();
}

} // namespace

void installAudioCaptionsApi(ObjectBuilder& audioObj)
{
    audioObj.def("caption", 2, &captionFn);
    audioObj.def("endCaption", 1, &endCaptionFn);
}

void installAudioCaptionsProps(ev::Value audioRoot)
{
    ev::bindNamespace(audioRoot, "bro.audio").prop<&captionsWanted>("captionsWanted");
}

void installDunderCaptions(ev::Value captionsRoot)
{
    ev::bindNamespace(captionsRoot, "__bro.captions").rawFn("state", 0, &captionsStateFn);
}

} // namespace bro::bronze_host
