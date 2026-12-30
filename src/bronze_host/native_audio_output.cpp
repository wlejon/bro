// `bro.audio.output` (docs/audio-output-api.js): the listener's audio output
// as the app and the settings panel see it. What the app lets apply (policy,
// allow), the output stage's meters and spectra, a curve's response, the
// output's delay, and reading a headphone correction file. The settings
// themselves are `audio.*` keys in bro.settings (engine/audio_output.h).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "engine/audio_output.h"
#include "engine/engine.h"
#include "util/json_in.h"

#include <broaudio/engine.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr const char* kGroupNames[broaudio::kSoundGroups] = {"music", "effects", "voice", "ambience", "interface"};

Value numberArray(const float* v, int n) {
    ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(n)));
    for (int i = 0; i < n; ++i) arr.set(ev::setElement(arr.get(), static_cast<uint32_t>(i), ev::fromDouble(v[i])));
    return arr.get();
}

Value pair(float a, float b) {
    const float v[2] = {a, b};
    return numberArray(v, 2);
}

Value policyValue(const engine::AudioOutputPolicy& p) {
    ObjectBuilder o;
    for (const char* name : engine::AudioOutputPolicy::kParts) o.set(name, p.part(name));
    return o.get();
}

std::string stringify(Value v) {
    ev::Persistent vp(v);
    auto jsonG = ev::globalValue("JSON");
    if (!jsonG.found || !ev::isObject(jsonG.value)) return {};
    ev::Persistent jp(jsonG.value);
    Value fn = ev::getProperty(jp.get(), "stringify");
    if (!ev::isFunction(fn)) return {};
    Value arg = vp.get();
    ev::CallResult r = ev::call(fn, jp.get(), std::span<const Value>(&arg, 1));
    if (r.thrown || ev::isUndefined(r.value)) return {};
    return ev::toUtf8(r.value);
}

double numArg(std::span<const Value> a, size_t i, double fallback) {
    return (a.size() > i && ev::isNumber(a[i])) ? ev::toDouble(a[i]) : fallback;
}

// Log-spaced frequencies from lo to hi, n of them, each a band's centre.
std::vector<float> logFreqs(int n, float lo, float hi) {
    std::vector<float> f(static_cast<size_t>(n));
    const float lr = std::log(hi / lo);
    for (int i = 0; i < n; ++i) f[static_cast<size_t>(i)] = lo * std::exp(lr * (static_cast<float>(i) + 0.5f) / static_cast<float>(n));
    return f;
}

// The curve a name stands for in the settings as they stand (whatever the
// app's policy: the panel shows the listener's curve), or a curve object.
bool curveFor(engine::Engine& eng, Value which, broaudio::EqCurve& out) {
    if (ev::isString(which)) {
        const std::string name = ev::toUtf8(which);
        auto* s = eng.settings();
        if (!s) return false;
        const broaudio::OutputConfig c = engine::buildOutputConfig(*s, engine::AudioOutputPolicy{}, broaudio::OutputConfig{});
        if (name == "eq") { out = c.tone; return true; }
        if (name == "correction") { out = c.correction; return true; }
        if (name == "hearing") { out = broaudio::hearingCurve(c.hearing); return true; }
        broaudio::SoundGroup g;
        if (broaudio::parseSoundGroup(name, g)) { out = c.groups[static_cast<size_t>(g)].eq; return true; }
        return false;
    }
    if (ev::isObject(which)) {
        util::JsonValue v;
        if (!util::parseJson(stringify(which), v)) return false;
        out = engine::curveFromJson(v);
        if (!v.isObject() || !v.find("on")) out.on = true;
        return true;
    }
    return false;
}

Value curveValue(const broaudio::EqCurve& c) {
    ev::CallResult r = ev::parseJson(engine::curveToJson(c));
    return r.thrown ? ev::createObject() : r.value;
}

} // namespace

void installAudioOutputApi(ObjectBuilder& audioObj) {
    ObjectBuilder out;

    {
        ev::Persistent groups(ev::makeArray(broaudio::kSoundGroups));
        for (uint32_t i = 0; i < broaudio::kSoundGroups; ++i)
            groups.set(ev::setElement(groups.get(), i, ev::fromUtf8(kGroupNames[i])));
        out.set("groups", groups.get());
        ev::Persistent parts(ev::makeArray(6));
        uint32_t i = 0;
        for (const char* p : engine::AudioOutputPolicy::kParts) parts.set(ev::setElement(parts.get(), i++, ev::fromUtf8(p)));
        out.set("parts", parts.get());
        out.set("hearingHz", numberArray(broaudio::OutputConfig::kHearingHz, broaudio::OutputConfig::kHearingBands));
    }

    out.def("policy", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        return policyValue(eng ? eng->audioOutputPolicy() : engine::AudioOutputPolicy{});
    });

    // allow(parts): an object of parts merged over the current policy, or
    // one of bro.json's forms (true, false, "exact", "none") replacing it.
    out.def("allow", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::undefined();
        if (a.empty()) return ev::throwTypeError("bro.audio.output.allow: parts are required");
        engine::AudioOutputPolicy p = eng->audioOutputPolicy();
        if (ev::isObject(a[0])) {
            util::JsonValue v;
            util::parseJson(stringify(a[0]), v);
            for (const auto& [name, val] : v.object) {
                bool* part = p.part(name);
                if (!part || val.type != util::JsonValue::Type::Bool)
                    return ev::throwTypeError("bro.audio.output.allow: parts are groups, eq, correction, hearing, spatial "
                                              "and dynamics, each true or false");
                *part = val.boolean;
            }
        } else {
            util::JsonValue v;
            if (ev::isBool(a[0])) { v.type = util::JsonValue::Type::Bool; v.boolean = ev::toBool(a[0]); }
            else { v.type = util::JsonValue::Type::String; v.string = ev::toUtf8(a[0]); }
            std::string why;
            if (!engine::parseAudioOutputPolicy(v, p, why)) return ev::throwTypeError("bro.audio.output.allow: " + why);
        }
        eng->allowAudioOutput(p);
        return policyValue(p);
    });

    out.def("meters", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        broaudio::Engine* ae = eng ? eng->existingAudioEngine() : nullptr;
        ObjectBuilder o;
        o.set("active", ae != nullptr);
        const broaudio::OutputMeters m = ae ? ae->output().meters() : broaudio::OutputMeters{};
        ObjectBuilder in, outM, groups;
        in.set("peak", pair(m.inPeak[0], m.inPeak[1]));
        in.set("rms", pair(m.inRms[0], m.inRms[1]));
        outM.set("peak", pair(m.outPeak[0], m.outPeak[1]));
        outM.set("rms", pair(m.outRms[0], m.outRms[1]));
        for (int g = 0; g < broaudio::kSoundGroups; ++g) groups.set(kGroupNames[g], static_cast<double>(m.groupPeak[g]));
        o.set("in", in.get());
        o.set("out", outM.get());
        o.set("groups", groups.get());
        o.set("groupsRouted", m.groupsRouted);
        o.set("night", static_cast<double>(m.nightReductionDb));
        o.set("limiter", static_cast<double>(m.limiterReductionDb));
        o.set("leveller", static_cast<double>(m.levellerGainDb));
        o.set("loudness", static_cast<double>(m.loudnessLufs));
        o.set("loudnessIn", static_cast<double>(m.loudnessInLufs));
        ObjectBuilder night;
        night.set("level", static_cast<double>(m.nightLevelDb));
        night.set("reference", static_cast<double>(m.nightRefDb));
        night.set("gain", static_cast<double>(m.nightGainDb));
        o.set("nightMode", night.get());
        o.set("hearingMix", static_cast<double>(m.hearingMix));
        return o.get();
    });

    // nightCurve(referenceDb = -30, fromDb = -80, toDb = 0, points = 81):
    // {levels, gains}: night mode's gain in dB for a moment at each level,
    // with the settings as they stand, against a mix at referenceDb.
    out.def("nightCurve", 4, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        auto* s = eng ? eng->settings() : nullptr;
        if (!s) return ev::null();
        const broaudio::OutputConfig c = engine::buildOutputConfig(*s, engine::AudioOutputPolicy{}, broaudio::OutputConfig{});
        const float ref = static_cast<float>(numArg(a, 0, -30.0));
        const float lo = static_cast<float>(numArg(a, 1, -80.0)), hi = static_cast<float>(numArg(a, 2, 0.0));
        const int n = std::clamp(static_cast<int>(numArg(a, 3, 81)), 2, 1024);
        std::vector<float> lv(static_cast<size_t>(n)), g(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            lv[static_cast<size_t>(i)] = lo + (hi - lo) * static_cast<float>(i) / static_cast<float>(n - 1);
            g[static_cast<size_t>(i)] = broaudio::OutputStage::nightGainDb(c.night, lv[static_cast<size_t>(i)], ref);
        }
        ObjectBuilder o;
        o.set("levels", numberArray(lv.data(), n));
        o.set("gains", numberArray(g.data(), n));
        return o.get();
    });

    // testTone({freq, level, ear, pulsed}) plays a hearing test's tone over
    // silence; testTone(null) stops it and the program returns.
    out.def("testTone", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        broaudio::Engine* ae = eng ? eng->audioEngine() : nullptr;
        if (!ae) return ev::throwTypeError("bro.audio.output.testTone: no audio device");
        broaudio::OutputStage::TestTone t;
        if (!a.empty() && ev::isObject(a[0])) {
            const Value o = a[0];
            auto num = [&](const char* k, double d) { Value v = ev::getProperty(o, k); return ev::isNumber(v) ? ev::toDouble(v) : d; };
            t.on = true;
            t.freq = static_cast<float>(num("freq", 1000.0));
            t.levelDb = static_cast<float>(num("level", -40.0));
            const Value ear = ev::getProperty(o, "ear");
            const std::string e = ev::isString(ear) ? ev::toUtf8(ear) : "both";
            t.ear = e == "left" ? -1 : e == "right" ? 1 : 0;
            const Value p = ev::getProperty(o, "pulsed");
            t.pulsed = ev::isUndefined(p) ? true : ev::toBool(p);
        }
        ae->output().setTestTone(t);
        return ev::undefined();
    });

    // spectrum(where = 'out', bins = 96, minHz = 20, maxHz = 20000): dB per
    // log-spaced band of the last ~85 ms, or null before any audio.
    out.def("spectrum", 4, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        broaudio::Engine* ae = eng ? eng->existingAudioEngine() : nullptr;
        if (!ae) return ev::null();
        const bool post = a.empty() || !ev::isString(a[0]) || ev::toUtf8(a[0]) != "in";
        const int bins = std::clamp(static_cast<int>(numArg(a, 1, 96)), 1, 1024);
        const float lo = static_cast<float>(numArg(a, 2, 20.0)), hi = static_cast<float>(numArg(a, 3, 20000.0));
        std::vector<float> db(static_cast<size_t>(bins));
        if (!ae->output().spectrum(post, db.data(), bins, lo, hi)) return ev::null();
        return numberArray(db.data(), bins);
    });

    // response(curve, bins = 128, minHz = 20, maxHz = 20000): {freqs, left,
    // right} in dB. curve: 'eq', 'correction', 'hearing', a group's name, or
    // a curve object ({on, preamp, bands}).
    out.def("response", 4, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng || a.empty()) return ev::null();
        broaudio::EqCurve curve;
        if (!curveFor(*eng, a[0], curve))
            return ev::throwTypeError("bro.audio.output.response: curve is 'eq', 'correction', 'hearing', a group's name or a curve object");
        const int bins = std::clamp(static_cast<int>(numArg(a, 1, 128)), 1, 2048);
        const float lo = static_cast<float>(numArg(a, 2, 20.0)), hi = static_cast<float>(numArg(a, 3, 20000.0));
        const std::vector<float> f = logFreqs(bins, lo, std::max(hi, lo * 1.01f));
        std::vector<float> l(static_cast<size_t>(bins)), r(static_cast<size_t>(bins));
        broaudio::Engine* ae = eng->existingAudioEngine();
        const int sr = ae ? ae->sampleRate() : 48000;
        broaudio::OutputStage::response(curve, sr, f.data(), bins, l.data(), r.data());
        ObjectBuilder o;
        o.set("freqs", numberArray(f.data(), bins));
        o.set("left", numberArray(l.data(), bins));
        o.set("right", numberArray(r.data(), bins));
        return o.get();
    });

    out.def("latency", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        broaudio::Engine* ae = eng ? eng->existingAudioEngine() : nullptr;
        const double dev = ae ? ae->outputLatencySeconds() * 1000.0 : 0.0;
        const double look = ae ? ae->limiterLookaheadSeconds() * 1000.0 : 0.0;
        ObjectBuilder o;
        o.set("deviceMs", dev);
        o.set("lookaheadMs", look);
        o.set("totalMs", dev + look);
        o.set("sampleRate", ae ? ae->sampleRate() : 0);
        return o.get();
    });

    // stream(): how the device is being kept fed.
    out.def("stream", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        broaudio::Engine* ae = eng ? eng->existingAudioEngine() : nullptr;
        if (!ae) return ev::null();
        const broaudio::StreamSideInfo s = ae->outputStreamInfo();
        const broaudio::DeviceStreamStats t = ae->outputStreamStats();
        ObjectBuilder o;
        o.set("device", ev::fromUtf8(s.deviceName));
        o.set("sampleRate", s.sampleRate);
        o.set("periodMs", s.periodSeconds * 1000.0);
        o.set("calls", static_cast<double>(t.callbacks));
        o.set("gaps", static_cast<double>(s.glitches));
        o.set("slowestMs", t.maxCallbackSeconds * 1000.0);
        return o.get();
    });

    // solo(group | null): hear one group alone, or all again. Never saved.
    out.def("solo", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::undefined();
        broaudio::SoundGroup g;
        if (!a.empty() && ev::isString(a[0]) && broaudio::parseSoundGroup(ev::toUtf8(a[0]), g))
            eng->soloAudioGroup(static_cast<int>(g));
        else if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0]))
            eng->soloAudioGroup(-1);
        else
            return ev::throwTypeError("bro.audio.output.solo: a group's name, or null");
        return ev::undefined();
    });
    out.def("soloed", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        const int g = eng ? eng->soloedAudioGroup() : -1;
        return g < 0 ? ev::null() : ev::fromUtf8(kGroupNames[g]);
    });

    out.def("watchGroups", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (broaudio::Engine* ae = eng ? eng->existingAudioEngine() : nullptr)
            ae->output().watchGroups(!a.empty() && ev::toBool(a[0]));
        return ev::undefined();
    });

    // parseCorrection(text): a parametric EQ in Equalizer APO's form (what
    // AutoEq publishes per headphone) as {on, preamp, bands}.
    out.def("parseCorrection", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isString(a[0])) return ev::throwTypeError("bro.audio.output.parseCorrection: text is required");
        broaudio::EqCurve c;
        std::string why;
        if (!engine::parseParametricEqText(ev::toUtf8(a[0]), c, why))
            return ev::throwTypeError("bro.audio.output.parseCorrection: " + why);
        return curveValue(c);
    });

    audioObj.set("output", out.get());
}

} // namespace bro::bronze_host
