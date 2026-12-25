#include "bronze_host/native_score.h"

#include "broaudio/engine.h"
#include "broaudio/io/audio_file.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_office.h"
#include "engine/engine.h"
#include "score/player.h"

#include <algorithm>
#include <cmath>
#include <memory>

extern "C" void bro_score_model_main();
extern "C" void bro_score_text_main();
extern "C" void bro_score_abc_main();
extern "C" void bro_score_midi_main();
extern "C" void bro_score_xml_main();
extern "C" void bro_score_theory_main();
extern "C" void bro_score_counterpoint_main();
extern "C" void bro_score_perform_main();
extern "C" void bro_score_instruments_main();
extern "C" void bro_score_play_main();
extern "C" void bro_score_glyphs_main();
extern "C" void bro_score_engrave_main();
extern "C" void bro_score_view_main();
extern "C" void bro_score_main();

namespace bro::bronze_host {

namespace {

using score::Instrument;
using score::Region;
using score::Sample;

HostClass g_fontClass, g_bankClass, g_instrumentClass, g_graphClass, g_playerClass;

struct Font {
    std::shared_ptr<score::SoundFont> font;
};
struct Sampled {
    std::shared_ptr<const Instrument> instrument;
};
struct Bank {
    std::shared_ptr<Instrument> instrument = std::make_shared<Instrument>();
    std::vector<std::shared_ptr<const Sample>> samples;
};
struct Graph {
    std::shared_ptr<const broaudio::SynthGraph> graph;
};
struct Playing {
    std::shared_ptr<score::Player> player;
    int playback = -1;
    // Dropped while it plays: it fades, and its playback ends by itself.
    ~Playing() {
        if (playback < 0) return;
        player->clear();
        player->finish(0);
    }
};

template <typename T>
T& self(const HostClass& c, Value v, const char* what) {
    auto* p = ev::isObject(v) ? static_cast<T*>(c.unwrap(v)) : nullptr;
    if (!p) ev::throwTypeError(std::string("bro.score: not ") + what);
    return *p;
}

std::string textAt(std::span<const Value> a, size_t i) { return i < a.size() && ev::isString(a[i]) ? ev::toUtf8(a[i]) : std::string(); }

broaudio::Engine* engineNow() {
    engine::Engine* e = hostEngine();
    return e ? e->existingAudioEngine() : nullptr;
}

// ---- instruments ----------------------------------------------------------------

Value handleOf(std::shared_ptr<const Instrument> i) {
    auto s = std::make_unique<Sampled>();
    s->instrument = std::move(i);
    return g_instrumentClass.createInstance(std::move(s));
}

Value openFont(Value, std::span<const Value> a) {
    std::vector<uint8_t> bytes;
    if (!officeBytes(argAt(a, 0), bytes)) return ev::throwTypeError("bro.score: a SoundFont's bytes are needed");
    std::string err;
    auto font = std::make_unique<Font>();
    font->font = score::SoundFont::open(std::move(bytes), err);
    if (!font->font) return ev::throwError("bro.score: " + err);
    return g_fontClass.createInstance(std::move(font));
}

void decorateFont(ObjectBuilder& b) {
    b.accessor("name", [](Value v, std::span<const Value>) -> Value { return ev::fromUtf8(self<Font>(g_fontClass, v, "a SoundFont").font->name()); }, nullptr);
    b.accessor("presets", [](Value v, std::span<const Value>) -> Value {
        const auto& list = self<Font>(g_fontClass, v, "a SoundFont").font->presets();
        return hostArrayOf(list.size(), [&](size_t i) -> Value {
            ObjectBuilder o;
            o.set("name", ev::fromUtf8(list[i].name));
            o.set("bank", ev::fromDouble(list[i].bank));
            o.set("program", ev::fromDouble(list[i].program));
            return o.get();
        });
    }, nullptr);
    b.def("instrument", 1, [](Value v, std::span<const Value> a) -> Value {
        std::string err;
        const double i = numAt(a, 0);
        auto made = self<Font>(g_fontClass, v, "a SoundFont").font->instrument(i >= 0 ? satCast<uint32_t>(i) : UINT32_MAX, err);
        if (!made) return ev::throwError("bro.score: " + err);
        return handleOf(std::move(made));
    });
}

struct Field {
    const char* name;
    float Region::*at;
};
constexpr Field kFields[] = {
    {"lowKey", &Region::lowKey}, {"highKey", &Region::highKey}, {"lowVelocity", &Region::lowVelocity}, {"highVelocity", &Region::highVelocity},
    {"fadeInLow", &Region::fadeInLow}, {"fadeInHigh", &Region::fadeInHigh}, {"fadeOutLow", &Region::fadeOutLow}, {"fadeOutHigh", &Region::fadeOutHigh},
    {"rootKey", &Region::rootKey}, {"keyTrack", &Region::keyTrack}, {"tune", &Region::tune}, {"gain", &Region::gain}, {"pan", &Region::pan},
    {"velocityTrack", &Region::velocityTrack}, {"modToPitch", &Region::modToPitch}, {"modToCutoff", &Region::modToCutoff},
    {"vibratoDelay", &Region::vibratoDelay}, {"vibratoRate", &Region::vibratoRate}, {"vibratoPitch", &Region::vibratoPitch},
    {"wheelVibrato", &Region::wheelVibrato}, {"lfoDelay", &Region::lfoDelay}, {"lfoRate", &Region::lfoRate}, {"lfoPitch", &Region::lfoPitch},
    {"lfoCutoff", &Region::lfoCutoff}, {"lfoGain", &Region::lfoGain}, {"cutoff", &Region::cutoff}, {"resonance", &Region::resonance},
    {"cutoffKeyTrack", &Region::cutoffKeyTrack}, {"cutoffVelocity", &Region::cutoffVelocity}, {"releaseDecay", &Region::releaseDecay},
    {"turns", &Region::turns}, {"turn", &Region::turn}, {"lowRandom", &Region::lowRandom}, {"highRandom", &Region::highRandom},
    {"group", &Region::group}, {"silencedBy", &Region::silencedBy}, {"switchLow", &Region::switchLow}, {"switchHigh", &Region::switchHigh},
    {"switchKey", &Region::switchKey}};

struct Reader {
    Value from;
    double number(const char* name, double otherwise) const {
        const Value v = ev::getProperty(from, name);
        return ev::isNumber(v) && std::isfinite(ev::toDouble(v)) ? ev::toDouble(v) : otherwise;
    }
    std::string text(const char* name) const {
        const Value v = ev::getProperty(from, name);
        return ev::isString(v) ? ev::toUtf8(v) : std::string();
    }
};

void readEnvelope(Value from, score::Envelope& e) {
    if (!ev::isObject(from)) return;
    const Reader r{from};
    const auto time = [&](const char* name, float otherwise) { return static_cast<float>(std::clamp(r.number(name, otherwise), 0.0, 1000.0)); };
    e.delay = time("delay", e.delay);
    e.attack = time("attack", e.attack);
    e.hold = time("hold", e.hold);
    e.decay = time("decay", e.decay);
    e.sustain = static_cast<float>(std::clamp(r.number("sustain", e.sustain), 0.0, 1.0));
    e.release = time("release", e.release);
}

Value addRegion(Value v, std::span<const Value> a) {
    Bank& bank = self<Bank>(g_bankClass, v, "a bank");
    const double index = numAt(a, 0);
    if (!bank.instrument || !(index >= 0) || index >= static_cast<double>(bank.samples.size()) || !ev::isObject(argAt(a, 1)))
        return ev::throwTypeError("bro.score: a region needs a sample of the bank and an object");
    const Reader from{a[1]};
    Region r;
    r.sample = bank.samples[static_cast<size_t>(index)];
    for (const Field& f : kFields) r.*f.at = static_cast<float>(std::clamp(from.number(f.name, r.*f.at), -1e6, 1e6));
    const double frames = r.sample->frames;
    r.start = static_cast<uint32_t>(std::clamp(from.number("start", 0), 0.0, frames));
    r.end = static_cast<uint32_t>(std::clamp(from.number("end", frames), 0.0, frames));
    r.loopStart = static_cast<uint32_t>(std::clamp(from.number("loopStart", 0), 0.0, frames));
    r.loopEnd = static_cast<uint32_t>(std::clamp(from.number("loopEnd", frames), 0.0, static_cast<double>(r.end)));
    const std::string loop = from.text("loop"), trigger = from.text("trigger"), filter = from.text("filter");
    r.loop = loop == "forever" ? score::LoopMode::Forever : loop == "held" ? score::LoopMode::WhileHeld : loop == "oneshot" ? score::LoopMode::OneShot : score::LoopMode::None;
    r.trigger = trigger == "release" ? score::Trigger::Release : trigger == "first" ? score::Trigger::First : trigger == "legato" ? score::Trigger::Legato : score::Trigger::Attack;
    r.filter = filter == "lowpass" ? score::FilterType::LowPass : filter == "highpass" ? score::FilterType::HighPass : filter == "bandpass" ? score::FilterType::BandPass : score::FilterType::None;
    r.turns = std::max(1.0f, r.turns);
    readEnvelope(ev::getProperty(a[1], "amp"), r.amp);
    readEnvelope(ev::getProperty(a[1], "mod"), r.mod);
    // [controller, low, high, ...]
    if (const Value gates = ev::getProperty(a[1], "gates"); ev::isObject(gates)) {
        std::vector<float> g;
        readFloatVector(gates, g);
        for (size_t i = 0; i + 2 < g.size(); i += 3) r.gates.push_back({static_cast<uint8_t>(std::clamp(g[i], 0.0f, 127.0f)), g[i + 1], g[i + 2]});
    }
    bank.instrument->regions.push_back(std::move(r));
    return ev::undefined();
}

Value addSample(Bank& bank, std::shared_ptr<Sample> s) {
    bank.samples.push_back(std::move(s));
    return ev::fromDouble(static_cast<double>(bank.samples.size() - 1));
}

void decorateBank(ObjectBuilder& b) {
    // addSamples(Float32Array interleaved, channels, rate) -> its number
    b.def("addSamples", 3, [](Value v, std::span<const Value> a) -> Value {
        Bank& bank = self<Bank>(g_bankClass, v, "a bank");
        auto data = std::make_shared<std::vector<float>>();
        const int channels = static_cast<int>(numAt(a, 1));
        const double rate = numAt(a, 2);
        if (!readFloatVector(argAt(a, 0), *data) || channels < 1 || channels > 2 || !(rate >= 100) || data->size() < static_cast<size_t>(channels))
            return ev::throwTypeError("bro.score: samples are a Float32Array of one or two channels, with its rate");
        auto s = std::make_shared<Sample>();
        s->f32 = data->data();
        s->channels = channels;
        s->frames = static_cast<uint32_t>(data->size() / static_cast<size_t>(channels));
        s->rate = rate;
        s->owner = data;
        return addSample(bank, std::move(s));
    });
    // addFile(bytes) -> {index, frames, rate, channels}: wav, flac, mp3 or ogg
    b.def("addFile", 1, [](Value v, std::span<const Value> a) -> Value {
        Bank& bank = self<Bank>(g_bankClass, v, "a bank");
        std::vector<uint8_t> bytes;
        if (!officeBytes(argAt(a, 0), bytes)) return ev::throwTypeError("bro.score: a sound file's bytes are needed");
        auto audio = std::make_shared<broaudio::AudioFileData>(broaudio::loadAudioFileFromMemory(bytes.data(), bytes.size()));
        if (!audio->valid()) return ev::throwError("bro.score: the sample does not decode" + (audio->error.empty() ? std::string() : ": " + audio->error));
        if (audio->channels > 2) return ev::throwError("bro.score: a sample has one or two channels");
        auto s = std::make_shared<Sample>();
        s->f32 = audio->samples.data();
        s->channels = audio->channels;
        s->frames = static_cast<uint32_t>(audio->numFrames);
        s->rate = audio->sampleRate;
        s->owner = audio;
        ObjectBuilder o;
        o.set("frames", ev::fromDouble(s->frames));
        o.set("rate", ev::fromDouble(s->rate));
        o.set("channels", ev::fromDouble(s->channels));
        o.set("index", addSample(bank, std::move(s)));
        return o.get();
    });
    b.def("addRegion", 2, addRegion);
    // instrument(name, firstSwitch) -> the instrument; the bank is done with.
    b.def("instrument", 2, [](Value v, std::span<const Value> a) -> Value {
        Bank& bank = self<Bank>(g_bankClass, v, "a bank");
        if (!bank.instrument || bank.instrument->regions.empty()) return ev::throwError("bro.score: the instrument has no regions");
        bank.instrument->name = textAt(a, 0);
        bank.instrument->firstSwitch = hasArg(a, 1) ? static_cast<int>(std::clamp(numAt(a, 1), -1.0, 127.0)) : -1;
        bank.instrument->finish();
        return handleOf(std::move(bank.instrument));
    });
}

// ---- synthesis graphs -------------------------------------------------------------

// A trigger from (overrides as JSON, seed) at `i`; false with `err`.
bool readTrigger(const Graph& g, std::span<const Value> a, size_t i, broaudio::SynthTrigger& t, std::string& err) {
    t.seed = u32At(a, i + 1);
    const std::string json = textAt(a, i);
    if (json.empty()) return true;
    try {
        t.overrides = g.graph->overridesFromJson(json);
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
    return true;
}

Value makeGraph(Value, std::span<const Value> a) {
    auto g = std::make_unique<Graph>();
    std::string err;
    try {
        g->graph = broaudio::SynthGraph::fromJson(textAt(a, 0));
    } catch (const std::exception& e) {
        err = e.what();
    }
    if (!err.empty() || !g->graph) return ev::throwTypeError("bro.score: " + err);
    g->graph->requestKernels();
    return g_graphClass.createInstance(std::move(g));
}

void decorateGraph(ObjectBuilder& b) {
    // level(params json, seed, seconds held): how loud its loudest 100 ms is
    b.def("level", 3, [](Value v, std::span<const Value> a) -> Value {
        const Graph& g = self<Graph>(g_graphClass, v, "a graph");
        broaudio::SynthTrigger t;
        std::string err;
        if (!readTrigger(g, a, 0, t, err)) return ev::throwRangeError("bro.score: " + err);
        return ev::fromDouble(score::graphLevel(g.graph, t, static_cast<float>(std::clamp(numAt(a, 2), 0.1, 5.0))));
    });
}

// ---- the player ---------------------------------------------------------------------

Playing& player(Value v) { return self<Playing>(g_playerClass, v, "a player"); }

Value makePlayer(Value, std::span<const Value> a) {
    auto p = std::make_unique<Playing>();
    double rate = numAt(a, 0);
    if (!(rate > 0)) {
        engine::Engine* e = hostEngine();
        broaudio::Engine* audio = e ? e->audioEngine() : nullptr;
        rate = audio ? audio->sampleRate() : 48000;
    }
    p->player = std::make_shared<score::Player>(static_cast<int>(std::clamp(rate, 8000.0, 384000.0)), u32At(a, 1));
    return g_playerClass.createInstance(std::move(p));
}

void decoratePlayer(ObjectBuilder& b) {
    b.accessor("position", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(player(v).player->position()); }, nullptr);
    b.accessor("voices", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(player(v).player->voices()); }, nullptr);
    b.accessor("sampleRate", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(player(v).player->sampleRate()); }, nullptr);
    // How long after it is mixed a sample is heard.
    b.accessor("latency", [](Value, std::span<const Value>) -> Value {
        const broaudio::Engine* e = engineNow();
        return ev::fromDouble(e ? e->totalPlayoutLatencySeconds() : 0);
    }, nullptr);

    // Events: each answers false when the ring is full.
    b.def("program", 3, [](Value v, std::span<const Value> a) -> Value {
        const Sampled& i = self<Sampled>(g_instrumentClass, argAt(a, 2), "an instrument");
        return ev::fromBool(player(v).player->program(numAt(a, 0), i32At(a, 1), i.instrument));
    });
    b.def("on", 5, [](Value v, std::span<const Value> a) -> Value {
        return ev::fromBool(player(v).player->noteOn(numAt(a, 0), i32At(a, 1), u32At(a, 2), static_cast<float>(numAt(a, 3)), static_cast<float>(numAt(a, 4))));
    });
    // (at, channel, note, graph, params json, seed, gain)
    b.def("graphOn", 7, [](Value v, std::span<const Value> a) -> Value {
        const Graph& g = self<Graph>(g_graphClass, argAt(a, 3), "a graph");
        broaudio::SynthTrigger t;
        std::string err;
        if (!readTrigger(g, a, 4, t, err)) return ev::throwRangeError("bro.score: " + err);
        return ev::fromBool(player(v).player->graphOn(numAt(a, 0), i32At(a, 1), u32At(a, 2), g.graph, t, static_cast<float>(std::clamp(numAt(a, 6), 0.0, 1000.0))));
    });
    b.def("off", 3, [](Value v, std::span<const Value> a) -> Value { return ev::fromBool(player(v).player->noteOff(numAt(a, 0), i32At(a, 1), u32At(a, 2))); });
    b.def("control", 4, [](Value v, std::span<const Value> a) -> Value {
        return ev::fromBool(player(v).player->controller(numAt(a, 0), i32At(a, 1), i32At(a, 2), static_cast<float>(numAt(a, 3))));
    });
    b.def("bend", 3, [](Value v, std::span<const Value> a) -> Value { return ev::fromBool(player(v).player->bend(numAt(a, 0), i32At(a, 1), static_cast<float>(numAt(a, 2)))); });
    b.def("finish", 1, [](Value v, std::span<const Value> a) -> Value { return ev::fromBool(player(v).player->finish(numAt(a, 0))); });
    b.def("clear", 0, [](Value v, std::span<const Value>) -> Value {
        player(v).player->clear();
        return ev::undefined();
    });
    b.def("reverb", 3, [](Value v, std::span<const Value> a) -> Value {
        player(v).player->setReverb(static_cast<float>(numAt(a, 0)), static_cast<float>(numAt(a, 1)), static_cast<float>(numAt(a, 2)));
        return ev::undefined();
    });

    // (channel, level, shift of the pan): heard at once
    b.def("mix", 3, [](Value v, std::span<const Value> a) -> Value {
        player(v).player->setMix(i32At(a, 0), static_cast<float>(numAt(a, 1)), static_cast<float>(numAt(a, 2)));
        return ev::undefined();
    });

    // The next frames, interleaved, of a player that is not playing live.
    b.def("render", 1, [](Value v, std::span<const Value> a) -> Value {
        Playing& p = player(v);
        if (p.playback >= 0) return ev::throwError("bro.score: the player is playing live");
        const auto frames = static_cast<size_t>(std::clamp(numAt(a, 0), 0.0, 3.3e7));  // what one typed array holds
        std::vector<float> out(frames * 2);
        float left[1024], right[1024];
        for (size_t done = 0; done < frames;) {
            const size_t n = std::min<size_t>(1024, frames - done);
            p.player->render(left, right, static_cast<int>(n));
            for (size_t i = 0; i < n; ++i) {
                out[(done + i) * 2] = left[i];
                out[(done + i) * 2 + 1] = right[i];
            }
            done += n;
        }
        return makeFloat32Array(out);
    });

    b.def("play", 2, [](Value v, std::span<const Value> a) -> Value {
        Playing& p = player(v);
        engine::Engine* host = hostEngine();
        broaudio::Engine* e = host ? host->audioEngine() : nullptr;
        if (!e) return ev::throwError("bro.score: there is no audio engine here");
        if (p.playback < 0) {
            p.playback = e->playSource(p.player, hasArg(a, 0) ? static_cast<float>(std::clamp(numAt(a, 0), 0.0, 100.0)) : 1.0f, i32At(a, 1));
            e->setPlaybackGroup(p.playback, broaudio::SoundGroup::Music);
        }
        return ev::fromDouble(p.playback);
    });
    b.def("pause", 1, [](Value v, std::span<const Value> a) -> Value {
        Playing& p = player(v);
        if (broaudio::Engine* e = engineNow(); e && p.playback >= 0) e->setPlaybackPlaying(p.playback, !boolAt(a, 0));
        return ev::undefined();
    });
    b.def("gain", 1, [](Value v, std::span<const Value> a) -> Value {
        Playing& p = player(v);
        if (broaudio::Engine* e = engineNow(); e && p.playback >= 0) e->setPlaybackGain(p.playback, static_cast<float>(std::clamp(numAt(a, 0), 0.0, 100.0)), 0.03f);
        return ev::undefined();
    });
    b.def("stop", 0, [](Value v, std::span<const Value>) -> Value {
        Playing& p = player(v);
        if (broaudio::Engine* e = engineNow(); e && p.playback >= 0) e->stopPlayback(p.playback);
        p.playback = -1;
        return ev::undefined();
    });
}

}  // namespace

void installScoreModule() {
    installOfficeHooks();
    const auto refuse = [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("bro.score makes these itself"); };
    g_fontClass.install("SoundFont", 0, refuse, decorateFont, /*global=*/false);
    g_bankClass.install("ScoreBank", 0, refuse, decorateBank, /*global=*/false);
    g_instrumentClass.install("ScoreInstrument", 0, refuse, nullptr, /*global=*/false);
    g_graphClass.install("ScoreGraph", 0, refuse, decorateGraph, /*global=*/false);
    g_playerClass.install("ScorePlayer", 0, refuse, decoratePlayer, /*global=*/false);

    ObjectBuilder b;
    b.def("openFont", 1, openFont);
    b.def("bank", 0, [](Value, std::span<const Value>) -> Value { return g_bankClass.createInstance(std::make_unique<Bank>()); });
    b.def("graph", 1, makeGraph);
    b.def("player", 2, makePlayer);
    ev::setProperty(ev::globalValue("globalThis").value, "__bro_score", b.get());

    ev::runEntry(bro_score_model_main);
    ev::runEntry(bro_score_text_main);
    ev::runEntry(bro_score_abc_main);
    ev::runEntry(bro_score_midi_main);
    ev::runEntry(bro_score_xml_main);
    ev::runEntry(bro_score_theory_main);
    ev::runEntry(bro_score_counterpoint_main);
    ev::runEntry(bro_score_perform_main);
    ev::runEntry(bro_score_instruments_main);
    ev::runEntry(bro_score_play_main);
    ev::runEntry(bro_score_glyphs_main);
    ev::runEntry(bro_score_engrave_main);
    ev::runEntry(bro_score_view_main);
    ev::runEntry(bro_score_main);
}

}  // namespace bro::bronze_host
