#include "engine/audio_output.h"

#include "engine/settings.h"
#include "util/json_in.h"
#include "util/json_out.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace bro::engine {

using broaudio::EqBand;
using broaudio::EqBandType;
using broaudio::EqChannel;
using broaudio::EqCurve;
using broaudio::OutputConfig;

bool* AudioOutputPolicy::part(std::string_view name)
{
    if (name == "groups") return &groups;
    if (name == "eq") return &eq;
    if (name == "correction") return &correction;
    if (name == "hearing") return &hearing;
    if (name == "spatial") return &spatial;
    if (name == "dynamics") return &dynamics;
    return nullptr;
}

bool AudioOutputPolicy::part(std::string_view name) const
{
    const bool* p = const_cast<AudioOutputPolicy*>(this)->part(name);
    return p ? *p : false;
}

bool parseAudioOutputPolicy(const util::JsonValue& v, AudioOutputPolicy& out, std::string& error)
{
    using T = util::JsonValue::Type;
    out = AudioOutputPolicy{};
    auto exact = [&] { out.groups = out.eq = out.spatial = out.dynamics = false; };
    if (v.type == T::Bool) {
        if (!v.boolean) exact();
        return true;
    }
    if (v.isString()) {
        if (v.string == "exact") { exact(); return true; }
        if (v.string == "none") { out = AudioOutputPolicy{false, false, false, false, false, false}; return true; }
        if (v.string == "all") return true;
        error = "\"audioOutput\" is true, false, \"exact\", \"none\" or an object of parts";
        return false;
    }
    if (v.isObject()) {
        for (const auto& [name, val] : v.object) {
            bool* p = out.part(name);
            if (!p || val.type != T::Bool) {
                error = "\"audioOutput\" parts are groups, eq, correction, hearing, spatial and dynamics, each true or false";
                return false;
            }
            *p = val.boolean;
        }
        return true;
    }
    error = "\"audioOutput\" is true, false, \"exact\", \"none\" or an object of parts";
    return false;
}

namespace {

constexpr const char* kGroups[broaudio::kSoundGroups] = {"music", "effects", "voice", "ambience", "interface"};

std::vector<AudioOutputKey> makeKeys()
{
    std::vector<AudioOutputKey> k = {
        {"audio.bypass", "false"},
        {"audio.eq.on", "true"},
        {"audio.eq.preamp", "0"},
        {"audio.eq.bands", "[]"},
        {"audio.correction.on", "false"},
        {"audio.correction.preamp", "0"},
        {"audio.correction.bands", "[]"},
        {"audio.correction.name", ""},
        {"audio.hearing.on", "false"},
        {"audio.hearing.left", "[0,0,0,0,0,0,0,0,0]"},
        {"audio.hearing.right", "[0,0,0,0,0,0,0,0,0]"},
        {"audio.hearing.strength", "1"},
        {"audio.hearing.compress", "0"},
        {"audio.stereo.balance", "0"},
        {"audio.stereo.width", "1"},
        {"audio.stereo.mono", "false"},
        {"audio.stereo.swap", "false"},
        {"audio.crossfeed.on", "false"},
        {"audio.crossfeed.amount", "0.5"},
        {"audio.night.on", "false"},
        {"audio.night.compress", "0.5"},
        {"audio.night.lift", "0.5"},
        {"audio.night.attack", "10"},
        {"audio.night.release", "300"},
        {"audio.night.window", "3"},
        {"audio.leveller.on", "false"},
        {"audio.leveller.target", "-20"},
        {"audio.leveller.maxBoost", "12"},
        {"audio.leveller.maxCut", "12"},
        {"audio.leveller.speed", "1"},
        {"audio.output.gain", "0"},
        {"audio.limiter.mode", "instant"},
    };
    // (Spelled out: the table holds pointers, so each group's keys are
    // literals, not built strings.)
    static const AudioOutputKey groupKeys[] = {
        {"audio.music.volume", "1"}, {"audio.music.muted", "false"}, {"audio.music.eq.on", "true"},
        {"audio.music.eq.preamp", "0"}, {"audio.music.eq.bands", "[]"},
        {"audio.effects.volume", "1"}, {"audio.effects.muted", "false"}, {"audio.effects.eq.on", "true"},
        {"audio.effects.eq.preamp", "0"}, {"audio.effects.eq.bands", "[]"},
        {"audio.voice.volume", "1"}, {"audio.voice.muted", "false"}, {"audio.voice.eq.on", "true"},
        {"audio.voice.eq.preamp", "0"}, {"audio.voice.eq.bands", "[]"},
        {"audio.ambience.volume", "1"}, {"audio.ambience.muted", "false"}, {"audio.ambience.eq.on", "true"},
        {"audio.ambience.eq.preamp", "0"}, {"audio.ambience.eq.bands", "[]"},
        {"audio.interface.volume", "1"}, {"audio.interface.muted", "false"}, {"audio.interface.eq.on", "true"},
        {"audio.interface.eq.preamp", "0"}, {"audio.interface.eq.bands", "[]"},
    };
    k.insert(k.end(), std::begin(groupKeys), std::end(groupKeys));
    return k;
}

struct Reader {
    const Settings& s;
    std::string text(const std::string& key) const { return s.getString(key); }
    bool flag(const std::string& key) const { return text(key) == "true"; }
    float num(const std::string& key, float fallback) const {
        const std::string t = text(key);
        if (t.empty()) return fallback;
        char* end = nullptr;
        const double d = std::strtod(t.c_str(), &end);
        return (end != t.c_str() && std::isfinite(d)) ? static_cast<float>(d) : fallback;
    }
    // A curve stored as <prefix>.on / .preamp / .bands.
    EqCurve curve(const std::string& prefix) const {
        EqCurve c;
        util::JsonValue bands;
        if (util::parseJson(text(prefix + ".bands"), bands)) c = curveFromJson(bands);
        c.on = flag(prefix + ".on");
        c.preampDb = std::clamp(num(prefix + ".preamp", 0.0f), -30.0f, 30.0f);
        return c;
    }
    // One value per audiogram frequency (OutputConfig::kHearingHz).
    void bands(const std::string& key, float (&out)[OutputConfig::kHearingBands]) const {
        util::JsonValue v;
        for (float& f : out) f = 0.0f;
        if (!util::parseJson(text(key), v) || !v.isArray()) return;
        for (size_t i = 0; i < v.array.size() && i < OutputConfig::kHearingBands; ++i)
            if (v.array[i].isNumber()) out[i] = std::clamp(static_cast<float>(v.array[i].number), -12.0f, 24.0f);
    }
};

const util::JsonValue* field(const util::JsonValue& o, const char* name) { return o.isObject() ? o.find(name) : nullptr; }

float numField(const util::JsonValue& o, const char* name, float fallback)
{
    const util::JsonValue* v = field(o, name);
    return (v && v->isNumber() && std::isfinite(v->number)) ? static_cast<float>(v->number) : fallback;
}

} // namespace

const std::vector<AudioOutputKey>& audioOutputKeys()
{
    static const std::vector<AudioOutputKey> keys = makeKeys();
    return keys;
}

void defineAudioOutputDefaults(Settings& settings)
{
    std::vector<std::pair<std::string, std::string>> defs;
    for (const auto& k : audioOutputKeys()) defs.emplace_back(k.key, k.fallback);
    settings.defineEngineDefaults(defs);
}

EqCurve curveFromJson(const util::JsonValue& v)
{
    using T = util::JsonValue::Type;
    EqCurve c;
    const util::JsonValue* bands = &v;
    if (v.isObject()) {
        if (const util::JsonValue* on = field(v, "on"); on && on->type == T::Bool) c.on = on->boolean;
        c.preampDb = numField(v, "preamp", 0.0f);
        bands = field(v, "bands");
    }
    if (!bands || !bands->isArray()) return c;
    for (const auto& b : bands->array) {
        if (!b.isObject()) continue;
        EqBand band;
        if (const util::JsonValue* t = field(b, "type"); t && t->isString() && !broaudio::parseEqBandType(t->string, band.type))
            continue;
        if (const util::JsonValue* ch = field(b, "channel"); ch && ch->isString()) broaudio::parseEqChannel(ch->string, band.channel);
        if (const util::JsonValue* on = field(b, "on"); on && on->type == T::Bool) band.on = on->boolean;
        band.freq = std::clamp(numField(b, "freq", 1000.0f), 10.0f, 24000.0f);
        band.gainDb = std::clamp(numField(b, "gain", 0.0f), -30.0f, 30.0f);
        band.q = std::clamp(numField(b, "q", 0.707f), 0.1f, 40.0f);
        band.slope = std::clamp(static_cast<int>(std::lround(numField(b, "slope", 12.0f))), 6, 48);
        if (!c.add(band)) break;
    }
    return c;
}

std::string curveToJson(const EqCurve& c)
{
    util::JsonOut j;
    j.beginObject().key("on").boolean(c.on).key("preamp").number(c.preampDb, 2).key("bands").beginArray();
    for (int i = 0; i < c.count; ++i) {
        const EqBand& b = c.bands[static_cast<size_t>(i)];
        j.beginObject()
            .key("type").string(broaudio::eqBandTypeName(b.type))
            .key("freq").number(b.freq, 1)
            .key("gain").number(b.gainDb, 2)
            .key("q").number(b.q, 3)
            .key("slope").integer(b.slope)
            .key("channel").string(broaudio::eqChannelName(b.channel))
            .key("on").boolean(b.on)
            .endObject();
    }
    j.endArray().endObject();
    return j.str();
}

OutputConfig buildOutputConfig(const Settings& settings, const AudioOutputPolicy& p, const OutputConfig& base)
{
    const Reader r{settings};
    OutputConfig c;
    c.limiter = base.limiter;
    const bool shape = !r.flag("audio.bypass");

    for (int g = 0; g < broaudio::kSoundGroups; ++g) {
        const std::string pre = std::string("audio.") + kGroups[g];
        auto& grp = c.groups[static_cast<size_t>(g)];
        if (!p.groups) continue;
        grp.volume = std::clamp(r.num(pre + ".volume", 1.0f), 0.0f, 2.0f);
        grp.muted = r.flag(pre + ".muted");
        if (shape) grp.eq = r.curve(pre + ".eq");
    }
    if (p.correction && shape) c.correction = r.curve("audio.correction");
    if (p.eq && shape) c.tone = r.curve("audio.eq");
    if (p.hearing) {
        c.hearing.on = shape && r.flag("audio.hearing.on");
        r.bands("audio.hearing.left", c.hearing.left);
        r.bands("audio.hearing.right", c.hearing.right);
        c.hearing.strength = std::clamp(r.num("audio.hearing.strength", 1.0f), 0.0f, 1.0f);
        c.hearing.compress = std::clamp(r.num("audio.hearing.compress", 0.0f), 0.0f, 1.0f);
        c.stereo.balance = std::clamp(r.num("audio.stereo.balance", 0.0f), -1.0f, 1.0f);
        c.stereo.mono = r.flag("audio.stereo.mono");
    }
    if (p.spatial && shape) {
        c.stereo.width = std::clamp(r.num("audio.stereo.width", 1.0f), 0.0f, 2.0f);
        c.stereo.swap = r.flag("audio.stereo.swap");
        c.crossfeed.on = r.flag("audio.crossfeed.on");
        c.crossfeed.amount = std::clamp(r.num("audio.crossfeed.amount", 0.5f), 0.0f, 1.0f);
    }
    if (p.dynamics && shape) {
        c.night.on = r.flag("audio.night.on");
        c.night.compress = std::clamp(r.num("audio.night.compress", 0.5f), 0.0f, 1.0f);
        c.night.lift = std::clamp(r.num("audio.night.lift", 0.5f), 0.0f, 1.0f);
        c.night.attackMs = std::clamp(r.num("audio.night.attack", 10.0f), 1.0f, 200.0f);
        c.night.releaseMs = std::clamp(r.num("audio.night.release", 300.0f), 20.0f, 3000.0f);
        c.night.windowS = std::clamp(r.num("audio.night.window", 3.0f), 0.5f, 20.0f);
        c.leveller.on = r.flag("audio.leveller.on");
        c.leveller.targetLufs = std::clamp(r.num("audio.leveller.target", -20.0f), -40.0f, -6.0f);
        c.leveller.maxBoostDb = std::clamp(r.num("audio.leveller.maxBoost", 12.0f), 0.0f, 24.0f);
        c.leveller.maxCutDb = std::clamp(r.num("audio.leveller.maxCut", 12.0f), 0.0f, 24.0f);
        c.leveller.speed = std::clamp(r.num("audio.leveller.speed", 1.0f), 0.25f, 4.0f);
    }
    c.outputGainDb = std::clamp(r.num("audio.output.gain", 0.0f), -30.0f, 18.0f);
    c.limiter.mode = r.text("audio.limiter.mode") == "lookahead" ? broaudio::LimiterMode::Lookahead
                                                                 : broaudio::LimiterMode::Instant;
    return c;
}

bool parseParametricEqText(std::string_view text, EqCurve& out, std::string& error)
{
    out = EqCurve{};
    out.on = true;
    std::istringstream in{std::string(text)};
    std::string line;
    int lineNo = 0, read = 0;
    auto lower = [](std::string s) { for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); return s; };
    while (std::getline(in, line)) {
        ++lineNo;
        std::istringstream ls(line);
        std::vector<std::string> tok;
        for (std::string t; ls >> t;) tok.push_back(t);
        if (tok.empty() || tok[0][0] == '#') continue;
        const std::string head = lower(tok[0]);
        if (head == "preamp:" && tok.size() >= 2) {
            out.preampDb = std::clamp(static_cast<float>(std::atof(tok[1].c_str())), -30.0f, 30.0f);
            ++read;
            continue;
        }
        if (head != "filter" && head.rfind("filter", 0) != 0) continue;
        // "Filter 1: ON PK Fc 105 Hz Gain -2.1 dB Q 0.70" (the number may be
        // glued to its colon or missing).
        size_t i = 1;
        while (i < tok.size() && lower(tok[i]) != "on" && lower(tok[i]) != "off") ++i;
        if (i + 1 >= tok.size()) { error = "line " + std::to_string(lineNo) + ": no ON/OFF and filter type"; return false; }
        EqBand b;
        b.on = lower(tok[i]) == "on";
        const std::string type = lower(tok[i + 1]);
        if (type == "pk" || type == "peq" || type == "modal") b.type = EqBandType::Bell;
        else if (type == "ls" || type == "lsc" || type == "lsq" || type == "lsc6" || type == "lsc12") b.type = EqBandType::LowShelf;
        else if (type == "hs" || type == "hsc" || type == "hsq" || type == "hsc6" || type == "hsc12") b.type = EqBandType::HighShelf;
        else if (type == "lp" || type == "lpq") b.type = EqBandType::HighCut;
        else if (type == "hp" || type == "hpq") b.type = EqBandType::LowCut;
        else if (type == "no") b.type = EqBandType::Notch;
        else if (type == "bp") b.type = EqBandType::BandPass;
        else { error = "line " + std::to_string(lineNo) + ": unknown filter type " + tok[i + 1]; return false; }
        for (size_t k = i + 2; k + 1 < tok.size(); ++k) {
            const std::string key = lower(tok[k]);
            const float val = static_cast<float>(std::atof(tok[k + 1].c_str()));
            if (key == "fc") b.freq = std::clamp(val, 10.0f, 24000.0f);
            else if (key == "gain") b.gainDb = std::clamp(val, -30.0f, 30.0f);
            else if (key == "q") b.q = std::clamp(val, 0.1f, 40.0f);
            else if (key == "bw" && k + 2 < tok.size() && lower(tok[k + 1]) == "oct") {
                // Bandwidth in octaves to Q.
                const double n = std::atof(tok[k + 2].c_str());
                const double p = std::pow(2.0, n);
                if (n > 0.0) b.q = std::clamp(static_cast<float>(std::sqrt(p) / (p - 1.0)), 0.1f, 40.0f);
            }
        }
        if (!out.add(b)) break;
        ++read;
    }
    if (read == 0) { error = "no \"Preamp:\" or \"Filter\" lines"; return false; }
    return true;
}

} // namespace bro::engine
