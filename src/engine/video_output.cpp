#include "engine/video_output.h"

#include "engine/settings.h"
#include "util/json_in.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace bro::engine {

bool* VideoOutputPolicy::part(std::string_view name)
{
    if (name == "picture") return &picture;
    if (name == "colorVision") return &colorVision;
    if (name == "quality") return &quality;
    if (name == "comfort") return &comfort;
    return nullptr;
}

bool VideoOutputPolicy::part(std::string_view name) const
{
    const bool* p = const_cast<VideoOutputPolicy*>(this)->part(name);
    return p ? *p : false;
}

bool parseVideoOutputPolicy(const util::JsonValue& v, VideoOutputPolicy& out, std::string& error)
{
    using T = util::JsonValue::Type;
    static const char* kShape = "\"videoOutput\" is true, false, \"exact\", \"none\" or an object of parts";
    out = VideoOutputPolicy{};
    auto exact = [&] { out.picture = out.quality = false; };
    if (v.type == T::Bool) {
        if (!v.boolean) exact();
        return true;
    }
    if (v.isString()) {
        if (v.string == "exact") { exact(); return true; }
        if (v.string == "none") { out = VideoOutputPolicy{false, false, false, false}; return true; }
        if (v.string == "all") return true;
        error = kShape;
        return false;
    }
    if (v.isObject()) {
        for (const auto& [name, val] : v.object) {
            bool* p = out.part(name);
            if (!p || val.type != T::Bool) {
                error = "\"videoOutput\" parts are picture, colorVision, quality and comfort, each true or false";
                return false;
            }
            *p = val.boolean;
        }
        return true;
    }
    error = kShape;
    return false;
}

const std::vector<VideoOutputKey>& videoOutputKeys()
{
    static const std::vector<VideoOutputKey> keys = {
        {"graphics.backgroundFps", "30"},
        {"graphics.picture.bypass", "false"},
        {"graphics.picture.brightness", "0"},
        {"graphics.picture.contrast", "1"},
        {"graphics.picture.gamma", "1"},
        {"graphics.picture.saturation", "1"},
        {"graphics.picture.temperature", "0"},
        {"graphics.picture.tint", "0"},
        {"graphics.picture.sharpen", "0"},
        {"graphics.picture.invert", "false"},
        {"graphics.colorVision.mode", "none"},
        {"graphics.colorVision.filter", "correct"},
        {"graphics.colorVision.strength", "1"},
        {"graphics.quality.antialiasing", "app"},
        {"graphics.quality.upscale", "0"},
        {"graphics.quality.sharpness", "-1"},
        {"graphics.quality.resolution", "1"},
        {"graphics.quality.shadows", "app"},
        {"graphics.quality.ambientOcclusion", "app"},
        {"graphics.quality.reflections", "app"},
        {"graphics.quality.bounce", "app"},
        {"graphics.quality.rayTracing", "true"},
        {"graphics.quality.bloom", "1"},
        {"graphics.quality.dither", "app"},
        {"graphics.quality.frameBudget", "0"},
        {"graphics.comfort.fov", "1"},
        {"graphics.comfort.lensEffects", "true"},
        {"graphics.comfort.reduceMotion", "false"},
        {"graphics.comfort.flashes", "mild"},
        {"graphics.comfort.vignette", "off"},
        {"graphics.comfort.vignetteStrength", "0.6"},
        {"graphics.comfort.centerDot", "off"},
        {"graphics.comfort.centerDotSize", "4"},
    };
    return keys;
}

void defineVideoOutputDefaults(Settings& settings)
{
    std::vector<std::pair<std::string, std::string>> defs;
    for (const auto& k : videoOutputKeys()) defs.emplace_back(k.key, k.fallback);
    settings.defineEngineDefaults(defs);
}

namespace {

struct Reader {
    const Settings& s;
    std::string text(const char* key) const { return s.getString(key); }
    bool flag(const char* key) const { return text(key) == "true"; }
    float num(const char* key, float fallback, float lo, float hi) const {
        const std::string t = text(key);
        char* end = nullptr;
        const double d = t.empty() ? 0.0 : std::strtod(t.c_str(), &end);
        if (t.empty() || end == t.c_str() || !std::isfinite(d)) return fallback;
        return std::clamp(static_cast<float>(d), lo, hi);
    }
    // "app" (-1), "off" (0), "on" (1).
    int choice(const char* key) const {
        const std::string t = text(key);
        return t == "off" ? 0 : t == "on" ? 1 : -1;
    }
};

using M3 = std::array<float, 9>;

constexpr M3 kIdentity{1, 0, 0, 0, 1, 0, 0, 0, 1};
// Rec. 709 luminance.
constexpr float kLr = 0.2126f, kLg = 0.7152f, kLb = 0.0722f;

M3 mul(const M3& a, const M3& b)
{
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    return r;
}

M3 lerp(const M3& a, const M3& b, float t)
{
    M3 r{};
    for (int i = 0; i < 9; ++i) r[i] = a[i] + (b[i] - a[i]) * t;
    return r;
}

// Each colour as one lacking a kind of cone sees it (Machado, Oliveira and
// Fernandes 2009, full severity, on linear sRGB).
constexpr M3 kProtan{0.152286f, 1.052583f, -0.204868f, 0.114503f, 0.786281f, 0.099216f,
                     -0.003882f, -0.048116f, 1.051998f};
constexpr M3 kDeutan{0.367322f, 0.860646f, -0.227968f, 0.280085f, 0.672501f, 0.047413f,
                     -0.011820f, 0.042940f, 0.968881f};
constexpr M3 kTritan{1.255528f, -0.076749f, -0.178779f, -0.078411f, 0.930809f, 0.147602f,
                     0.004733f, 0.691367f, 0.303900f};
constexpr M3 kMono{kLr, kLg, kLb, kLr, kLg, kLb, kLr, kLg, kLb};
// Correction (daltonizing): what such an eye loses is moved into the
// channels it still tells apart: red's difference into green and blue for
// a red or green weakness, blue's into red and green for a blue one.
constexpr M3 kShiftRedGreen{0, 0, 0, 0.7f, 1, 0, 0.7f, 0, 1};
constexpr M3 kShiftBlue{1, 0, 0.7f, 0, 1, 0.7f, 0, 0, 0};

M3 colorVision(const Reader& r)
{
    const std::string mode = r.text("graphics.colorVision.mode");
    const float k = r.num("graphics.colorVision.strength", 1.0f, 0.0f, 1.0f);
    const M3* sim = mode == "protan" ? &kProtan : mode == "deutan" ? &kDeutan : mode == "tritan" ? &kTritan
                  : mode == "mono" ? &kMono : nullptr;
    if (!sim || k <= 0.0f) return kIdentity;
    if (mode == "mono" || r.text("graphics.colorVision.filter") == "simulate") return lerp(kIdentity, *sim, k);
    M3 lost{};
    for (int i = 0; i < 9; ++i) lost[i] = kIdentity[i] - (*sim)[i];
    const M3 moved = mul(mode == "tritan" ? kShiftBlue : kShiftRedGreen, lost);
    M3 out{};
    for (int i = 0; i < 9; ++i) out[i] = kIdentity[i] + k * moved[i];
    return out;
}

} // namespace

render::PictureAdjust buildPicture(const Settings& settings, const VideoOutputPolicy& policy)
{
    const Reader r{settings};
    render::PictureAdjust p;
    M3 m = kIdentity;
    if (policy.picture && !r.flag("graphics.picture.bypass")) {
        p.brightness = r.num("graphics.picture.brightness", 0.0f, -0.5f, 0.5f);
        p.contrast = r.num("graphics.picture.contrast", 1.0f, 0.25f, 3.0f);
        p.gamma = r.num("graphics.picture.gamma", 1.0f, 0.4f, 2.5f);
        p.sharpen = r.num("graphics.picture.sharpen", 0.0f, 0.0f, 1.0f);
        p.invert = r.flag("graphics.picture.invert");
        // White balance: warmer lifts red and lowers blue, a magenta tint
        // lowers green; the gains keep white's luminance.
        const float t = r.num("graphics.picture.temperature", 0.0f, -1.0f, 1.0f);
        const float tint = r.num("graphics.picture.tint", 0.0f, -1.0f, 1.0f);
        float gr = 1.0f + 0.15f * t, gg = 1.0f - 0.1f * tint, gb = 1.0f - 0.15f * t;
        const float l = kLr * gr + kLg * gg + kLb * gb;
        gr /= l; gg /= l; gb /= l;
        const M3 wb{gr, 0, 0, 0, gg, 0, 0, 0, gb};
        const float s = r.num("graphics.picture.saturation", 1.0f, 0.0f, 3.0f);
        const M3 sat = lerp(kMono, kIdentity, s);
        m = mul(sat, wb);
    }
    if (policy.colorVision) m = mul(colorVision(r), m);
    // Flash reduction, whatever the app's policy: how fast the screen's mean
    // light may rise (relative luminance per second). Mild lets black reach
    // white in half a second; strong takes two.
    const std::string flashes = r.text("graphics.comfort.flashes");
    p.flashRise = flashes == "strong" ? 0.5f : flashes == "off" ? 0.0f : 2.0f;
    // Motion comfort over 3D, whatever the app's policy too: a vignette as
    // the camera moves (or always), and a centre mark.
    const std::string vig = r.text("graphics.comfort.vignette");
    if (vig == "moving" || vig == "always") {
        p.vignette = r.num("graphics.comfort.vignetteStrength", 0.6f, 0.0f, 0.9f);
        p.vignetteAlways = vig == "always";
    }
    const std::string dot = r.text("graphics.comfort.centerDot");
    p.centerDot = dot == "dot" ? 1 : dot == "cross" ? 2 : 0;
    p.dotSize = r.num("graphics.comfort.centerDotSize", 4.0f, 2.0f, 16.0f);
    for (int i = 0; i < 9; ++i) p.color[i] = std::fabs(m[i] - kIdentity[i]) < 1e-6f ? kIdentity[i] : m[i];
    return p;
}

scene::QualityOverride buildQualityOverride(const Settings& settings, const VideoOutputPolicy& policy)
{
    const Reader r{settings};
    scene::QualityOverride q;
    if (policy.quality) {
        const std::string aa = r.text("graphics.quality.antialiasing");
        using Q = scene::QualityOverride;
        q.antialiasing = aa == "off" ? Q::AaOff : aa == "fxaa" ? Q::AaFxaa : aa == "taa" ? Q::AaTemporal
                       : aa == "msaa2" ? Q::AaMsaa2 : aa == "msaa4" ? Q::AaMsaa4 : aa == "msaa8" ? Q::AaMsaa8
                       : Q::AaApp;
        q.temporalScale = r.num("graphics.quality.upscale", 0.0f, 0.0f, 1.0f);
        q.sharpness = r.num("graphics.quality.sharpness", -1.0f, -1.0f, 1.0f);
        q.resolution = r.num("graphics.quality.resolution", 1.0f, 0.25f, 2.0f);
        const std::string sh = r.text("graphics.quality.shadows");
        if (sh == "low") { q.shadowTaps = 1; q.contactShadows = 0.0f; q.shadowCoarser = 1; q.shadowThrift = 3.0f; }
        else if (sh == "medium") { q.shadowTaps = 3; q.shadowThrift = 2.0f; }
        else if (sh == "high") { q.shadowTaps = 5; }
        else if (sh == "ultra") { q.shadowTaps = 5; q.contactShadows = 32.0f; }
        q.ssao = r.choice("graphics.quality.ambientOcclusion");
        q.reflections = r.choice("graphics.quality.reflections");
        q.bounce = r.choice("graphics.quality.bounce");
        q.dither = r.choice("graphics.quality.dither");
        q.rayTracing = r.text("graphics.quality.rayTracing") != "false";
        q.bloom = r.num("graphics.quality.bloom", 1.0f, 0.0f, 3.0f);
        q.frameBudgetMs = r.num("graphics.quality.frameBudget", 0.0f, 0.0f, 100.0f);
    }
    if (policy.comfort) {
        q.fovScale = r.num("graphics.comfort.fov", 1.0f, 0.5f, 2.0f);
        if (!r.flag("graphics.comfort.lensEffects") || r.flag("graphics.comfort.reduceMotion")) q.lensEffects = 0;
    }
    return q;
}

bool reducedMotion(const Settings& settings, const VideoOutputPolicy& policy)
{
    return policy.comfort && settings.getString("graphics.comfort.reduceMotion") == "true";
}

double backgroundFps(const Settings& settings)
{
    const std::string t = settings.getString("graphics.backgroundFps");
    const double v = t.empty() ? 30.0 : std::strtod(t.c_str(), nullptr);
    return std::isfinite(v) && v > 0.0 ? std::clamp(v, 1.0, 1000.0) : 0.0;
}

} // namespace bro::engine
