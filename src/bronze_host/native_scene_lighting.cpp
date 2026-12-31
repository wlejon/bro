// native_scene_lighting.cpp — SceneGraph tone map, exposure, ambient, wind,
// fog, and atmosphere bindings extracted from native_scene_core.cpp.

#include "bronze_host/native_scene_internal.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

bool isNumericList(Value v) {
    if (ev::typedArrayInfo(v).data) return true;
    if (!ev::isObject(v)) return false;
    return ev::isNumber(ev::getProperty(v, "length"));
}

bool readOptFloat(Value opts, const char* k, float& dst) {
    Value v = ev::getProperty(opts, k);
    if (ev::isUndefined(v) || ev::isNull(v)) return false;
    double d = ev::toDouble(v);
    if (std::isfinite(d)) dst = static_cast<float>(d);
    return true;
}

void readOptClamped(Value opts, const char* k, float& dst, float lo, float hi) {
    Value v = ev::getProperty(opts, k);
    if (ev::isUndefined(v) || ev::isNull(v)) return;
    double d = ev::toDouble(v);
    if (std::isfinite(d)) dst = std::clamp(static_cast<float>(d), lo, hi);
}

Value sgSetToneMap(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::SceneRenderer::ToneMap mode = scene::SceneRenderer::ToneMap::ACES;
    float gamma = 2.2f, white = 0.0f, night = 0.0f;
    if (givenOptions(a, "setToneMap", "{ mode, gamma, whiteBalance, nightVision }")) {
        const ev::Persistent opts(a[0]);
        readOptClamped(opts.get(), "whiteBalance", white, 0.0f, 25000.0f);
        readOptClamped(opts.get(), "nightVision", night, 0.0f, 1.0f);
        Value modeV = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(modeV)) {
            std::string m = ev::toUtf8(modeV);
            if (m == "linear") mode = scene::SceneRenderer::ToneMap::Linear;
            else if (m == "reinhard") mode = scene::SceneRenderer::ToneMap::Reinhard;
            else if (m == "agx") mode = scene::SceneRenderer::ToneMap::AgX;
            else if (m != "aces")
                return ev::throwTypeError("setToneMap: no mode '" + m + "' (it takes aces, agx, reinhard, linear)");
        }
        Value wpV = ev::getProperty(opts.get(), "whitePoint");
        if (ev::isUndefined(wpV)) wpV = ev::getProperty(opts.get(), "gamma");
        if (!ev::isUndefined(wpV)) gamma = static_cast<float>(ev::toDouble(wpV));
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setToneMap(mode, gamma, white, night);
    return ev::undefined();
}

Value sgSetExposure(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::ExposureSettings e;
    if (givenOptions(a, "setExposure", "{ mode, ev, compensation, minEv, maxEv, ... }")) {
        const ev::Persistent opts(a[0]);
        Value modeV = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(modeV) && !ev::isNull(modeV)) {
            const std::string m = ev::toUtf8(modeV);
            if (m == "auto") e.mode = scene::ExposureSettings::Mode::Auto;
            else if (m != "fixed") return ev::throwTypeError("setExposure: no mode '" + m + "' (it takes fixed, auto)");
        }
        readOptClamped(opts.get(), "ev", e.ev100, -30.0f, 40.0f);
        readOptClamped(opts.get(), "compensation", e.compensation, -20.0f, 20.0f);
        readOptClamped(opts.get(), "speedUp", e.speedUp, 0.0f, 1000.0f);
        readOptClamped(opts.get(), "speedDown", e.speedDown, 0.0f, 1000.0f);
        readOptClamped(opts.get(), "minEv", e.minEv, -30.0f, 40.0f);
        readOptClamped(opts.get(), "maxEv", e.maxEv, -30.0f, 40.0f);
        readOptClamped(opts.get(), "lowPercent", e.lowPercent, 0.0f, 1.0f);
        readOptClamped(opts.get(), "highPercent", e.highPercent, 0.0f, 1.0f);
        Value meterV = ev::getProperty(opts.get(), "meter");
        if (!ev::isUndefined(meterV) && !ev::isNull(meterV)) {
            const std::string m = ev::toUtf8(meterV);
            if (m == "incident") e.meter = scene::ExposureSettings::Meter::Incident;
            else if (m != "reflected")
                return ev::throwTypeError("setExposure: no meter '" + m + "' (it takes reflected, incident)");
        }
    }
    if (e.maxEv < e.minEv) std::swap(e.minEv, e.maxEv);
    if (e.highPercent < e.lowPercent) std::swap(e.lowPercent, e.highPercent);
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setExposure(e);
    return ev::undefined();
}

Value sgSetAmbient(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float r = 0.03f, gr = 0.03f, b = 0.03f;
    bool withSky = false;
    if (a.size() >= 3 && ev::isNumber(a[0]) && ev::isNumber(a[1]) && ev::isNumber(a[2])) {
        r = static_cast<float>(ev::toDouble(a[0]));
        gr = static_cast<float>(ev::toDouble(a[1]));
        b = static_cast<float>(ev::toDouble(a[2]));
    } else if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        std::vector<double> col;
        if (readSceneDoubles(opts.get(), col) && col.size() >= 3) {
            r = static_cast<float>(col[0]);
            gr = static_cast<float>(col[1]);
            b = static_cast<float>(col[2]);
        } else {
            if (const Value v = ev::getProperty(opts.get(), "withSky"); !ev::isUndefined(v)) withSky = ev::toBool(v);
            Value colV = ev::getProperty(opts.get(), "color");
            const bool colored = readSceneDoubles(colV, col) && col.size() >= 3;
            if (colored) {
                r = static_cast<float>(col[0]);
                gr = static_cast<float>(col[1]);
                b = static_cast<float>(col[2]);
            }
            const Value intensityV = ev::getProperty(opts.get(), "intensity");
            if (ev::isNumber(intensityV)) {
                const float by = static_cast<float>(ev::toDouble(intensityV));
                if (!colored) r = gr = b = 1.0f;
                r *= by, gr *= by, b *= by;
            } else if (!colored) {
                return ev::throwTypeError("setAmbient: expected [r, g, b], (r, g, b) or { color: [r, g, b], intensity }");
            }
        }
    } else if (!a.empty() && !ev::isUndefined(a[0]) && !ev::isNull(a[0])) {
        return ev::throwTypeError("setAmbient: expected [r, g, b], (r, g, b) or { color: [r, g, b], intensity }");
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setAmbient(r, gr, b, withSky);
    return ev::undefined();
}

Value sgSetWind(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();

    float dx = 1.0f, dy = 0.0f, dz = 0.0f, strength = 0.0f, frequency = 1.5f;
    scene::WindFieldParams wf = g->windFieldParams();

    if (!a.empty() && isNumericList(a[0])) {
        const bromath::Vec3 dir = requireVec3(a[0], "setWind", "direction");
        dx = dir.x; dy = dir.y; dz = dir.z;
        if (a.size() >= 2 && !ev::isUndefined(a[1])) strength = static_cast<float>(ev::toDouble(a[1]));
    } else if (givenOptions(a, "setWind", "{ direction, strength, speed, gust, ... } or (direction, strength)")) {
        const ev::Persistent opts(a[0]);
        if (Value dirV = ev::getProperty(opts.get(), "direction"); !ev::isUndefined(dirV)) {
            const bromath::Vec3 dir = requireVec3(dirV, "setWind", "direction");
            dx = dir.x; dy = dir.y; dz = dir.z;
        }
        readOptFloat(opts.get(), "strength", strength);
        readOptFloat(opts.get(), "frequency", frequency);
        readOptClamped(opts.get(), "speed", wf.speed, 0.0f, 100.0f);
        readOptClamped(opts.get(), "gust", wf.gust, 0.0f, 10.0f);
        readOptClamped(opts.get(), "gustSpeed", wf.gustSpeed, 0.0f, 200.0f);
        readOptClamped(opts.get(), "gustScale", wf.gustScale, 1.0f, 10000.0f);
        readOptClamped(opts.get(), "drift", wf.drift, 0.0f, 3.14159265f);
    }

    g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    g->setWind(dx, dy, dz, strength, frequency);
    g->setWindField(wf);
    return ev::undefined();
}

Value sgSetWetness(Value self, std::span<const Value> a) {
    const double amount = a.empty() ? 0.0 : ev::toDouble(a[0]);
    if (auto* g = unwrapSceneGraph(self)) g->setWetness(static_cast<float>(amount));
    return ev::undefined();
}

Value sgSetDrawn(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::DrawnLook look;
    if (givenOptions(a, "setDrawn", "{ edge, flat, shade, skin, rim, rich, lines, line, lineReach, brush } or null")) {
        const ev::Persistent opts(a[0]);
        look.on = true;
        readOptClamped(opts.get(), "edge", look.edge, 0.002f, 1.0f);
        readOptClamped(opts.get(), "flat", look.flat, 0.0f, 1.0f);
        readOptClamped(opts.get(), "rim", look.rim, 0.0f, 4.0f);
        readOptClamped(opts.get(), "rich", look.rich, 0.0f, 4.0f);
        readOptClamped(opts.get(), "lines", look.lines, 0.0f, 1.0f);
        readOptClamped(opts.get(), "lineReach", look.lineReach, 0.1f, 1e6f);
        readOptClamped(opts.get(), "brush", look.brush, 0.0f, 6.0f);
        if (Value v = ev::getProperty(opts.get(), "shade"); !ev::isUndefined(v)) {
            const bromath::Vec3 c = requireVec3(v, "setDrawn", "shade");
            look.shade[0] = c.x; look.shade[1] = c.y; look.shade[2] = c.z;
        }
        if (Value v = ev::getProperty(opts.get(), "skin"); !ev::isUndefined(v)) {
            const bromath::Vec3 c = requireVec3(v, "setDrawn", "skin");
            look.skin[0] = c.x; look.skin[1] = c.y; look.skin[2] = c.z;
        }
        if (Value v = ev::getProperty(opts.get(), "line"); !ev::isUndefined(v)) {
            const bromath::Vec3 c = requireVec3(v, "setDrawn", "line");
            look.line[0] = c.x; look.line[1] = c.y; look.line[2] = c.z;
        }
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setDrawn(look);
    return ev::undefined();
}

Value sgSetClearView(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::ClearView view;
    if (givenOptions(a, "setClearView", "{ at, radius, floor, left, boxes } or null")) {
        const ev::Persistent opts(a[0]);
        view.radius = 1.5f;
        readOptClamped(opts.get(), "radius", view.radius, 0.01f, 1e4f);
        readOptClamped(opts.get(), "left", view.left, 0.0f, 1.0f);
        float floor = -1e9f;
        readOptClamped(opts.get(), "floor", floor, -1e9f, 1e9f);
        view.floor = floor;
        const bromath::Vec3 at = requireVec3(ev::getProperty(opts.get(), "at"), "setClearView", "at");
        view.at[0] = at.x; view.at[1] = at.y; view.at[2] = at.z;
        const ev::Persistent boxes(ev::getProperty(opts.get(), "boxes"));
        const uint32_t many = ev::isObject(boxes.get()) ? static_cast<uint32_t>(ev::toDouble(ev::getProperty(boxes.get(), "length"))) : 0;
        for (uint32_t i = 0, k = 0; i < many && k < scene::ClearView::kBoxes; ++i) {
            const ev::Persistent box(ev::getElement(boxes.get(), i));
            scene::ClearView::Box b;
            b.gone = 1.0f;
            readOptClamped(box.get(), "gone", b.gone, 0.0f, 1.0f);
            const bromath::Vec3 mid = requireVec3(ev::getProperty(box.get(), "at"), "setClearView", "boxes.at");
            const bromath::Vec3 half = requireVec3(ev::getProperty(box.get(), "half"), "setClearView", "boxes.half");
            b.at[0] = mid.x; b.at[1] = mid.y; b.at[2] = mid.z;
            b.half[0] = half.x; b.half[1] = half.y; b.half[2] = half.z;
            readOptClamped(box.get(), "yaw", b.yaw, -1e4f, 1e4f);
            if (b.gone > 0.0f) view.boxes[k++] = b;
        }
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setClearView(view);
    return ev::undefined();
}

Value sgSetSnow(Value self, std::span<const Value> a) {
    const double cover = a.empty() ? 0.0 : ev::toDouble(a[0]);
    const double rise = a.size() < 2 || a[1].isUndefined() ? 0.0 : ev::toDouble(a[1]);
    if (auto* g = unwrapSceneGraph(self)) g->setSnow(static_cast<float>(cover), static_cast<float>(rise));
    return ev::undefined();
}

Value sgWindAt(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    bool hasX = false, hasZ = false;
    double x = 0.0, z = 0.0;
    if (!a.empty() && isNumericList(a[0])) {
        std::vector<double> pts;
        if (readSceneDoubles(a[0], pts)) {
            if (!pts.empty()) { x = pts[0]; hasX = true; }
            if (pts.size() > 2) { z = pts[2]; hasZ = true; }
            else if (pts.size() > 1) { z = pts[1]; hasZ = true; }
        }
    } else if (!a.empty() && !ev::isUndefined(a[0])) {
        Value zVal = (a.size() >= 3 && !ev::isUndefined(a[2])) ? a[2] : (a.size() >= 2 ? a[1] : ev::undefined());
        if (!ev::isUndefined(zVal)) {
            const ev::Persistent zP(zVal);
            x = ev::toDouble(a[0]);
            z = ev::toDouble(zP.get());
            hasX = true;
            hasZ = true;
        }
    }
    if (!hasX || !hasZ) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.windAt: x and z are required");
    }
    auto* g = unwrapSceneGraph(selfP.get());
    if (!std::isfinite(x) || !std::isfinite(z)) return ev::throwTypeError("windAt: x and z are finite numbers");
    if (!g) return ev::null();
    const scene::WindSample w = scene::windAt(g->windField(), static_cast<float>(x), static_cast<float>(z));
    ev::ObjectBuilder res;
    res.set("velocity", makeSceneNumArray({w.velocity[0], w.velocity[1], w.velocity[2]}));
    res.set("gust", static_cast<double>(w.gust));
    res.set("speed", static_cast<double>(w.speed));
    return res.get();
}

Value sgWindState(Value self, std::span<const Value>) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::null();
    const float* d = g->windDirection();
    const scene::WindFieldParams& p = g->windFieldParams();
    const scene::WindFieldState s = g->windField();
    ev::ObjectBuilder res;
    res.set("direction", makeSceneNumArray({d[0], d[1], d[2]}));
    res.set("strength", static_cast<double>(g->windStrength()));
    res.set("frequency", static_cast<double>(g->windFrequency()));
    res.set("speed", static_cast<double>(p.speed));
    res.set("gust", static_cast<double>(p.gust));
    res.set("gustSpeed", static_cast<double>(p.gustSpeed));
    res.set("gustScale", static_cast<double>(p.gustScale));
    res.set("drift", static_cast<double>(p.drift));
    res.set("time", static_cast<double>(g->windTime()));
    {
        ev::ObjectBuilder now;
        now.set("direction", makeSceneNumArray({s.dirX, 0.0, s.dirZ}));
        now.set("speed", static_cast<double>(s.base));
        res.set("now", now.get());
    }
    return res.get();
}

Value sgSetFog(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float start = 0.0f, end = 0.0f, r = 0.0f, gr = 0.0f, b = 0.0f, density = 0.0f, hFalloff = 0.0f;
    bool heightGiven = false;
    double height = 0.0;
    std::string mode;

    if (givenOptions(a, "setFog", "{ color, density, start, end, height, heightFalloff, mode }")) {
        const ev::Persistent opts(a[0]);
        Value v = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(v)) mode = ev::toUtf8(v);

        float ca = 1.0f;
        if (Value colV = ev::getProperty(opts.get(), "color");
            !parseColorValue(colV, r, gr, b, ca) && !ev::isUndefined(colV) && !ev::isNull(colV))
            return ev::throwTypeError("setFog: color is a CSS colour or [r, g, b]");
        readOptFloat(opts.get(), "density", density);
        if (!readOptFloat(opts.get(), "startDistance", start)) readOptFloat(opts.get(), "start", start);
        readOptFloat(opts.get(), "end", end);
        readOptFloat(opts.get(), "heightFalloff", hFalloff);
        v = ev::getProperty(opts.get(), "height");
        if (!ev::isUndefined(v)) { heightGiven = true; height = ev::toDouble(v); }
        v = ev::getProperty(opts.get(), "enabled");
        if (!ev::isUndefined(v) && !ev::toBool(v)) mode = "none";
    }

    if (heightGiven && hFalloff > 0.0f && density > 0.0f && std::isfinite(height)) {
        const double scaled = static_cast<double>(density) * std::exp(static_cast<double>(hFalloff) * height);
        density = std::isfinite(scaled) ? static_cast<float>(std::min(scaled, 1e30)) : 1e30f;
    }
    if (mode == "linear") density = 0.0f;
    if (mode == "none" || mode == "off") { density = 0.0f; end = 0.0f; }

    if (auto* g = unwrapSceneGraph(selfP.get())) {
        g->setFog(start, end, r, gr, b);
        g->setFogExp(density, hFalloff, start);
    }
    return ev::undefined();
}

Value sgSetAtmosphere(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::AtmosphereParams atmo;
    atmo.enabled = true;
    if (!a.empty() && ev::isNull(a[0])) {
        atmo.enabled = false;
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setAtmosphere(atmo);
        return ev::undefined();
    }
    if (!a.empty() && !ev::isObject(a[0]) && !ev::isUndefined(a[0]) && !ev::isBool(a[0]))
        return ev::throwTypeError("setAtmosphere: expected an options object, or null to turn it off");
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        auto readOpt = [&](const char* k, float& field, float lo, float hi) {
            Value v = ev::getProperty(opts.get(), k);
            if (ev::isUndefined(v) || ev::isNull(v)) return;
            double d = ev::toDouble(v);
            if (std::isfinite(d)) field = std::clamp(static_cast<float>(d), lo, hi);
        };
        auto readRgb = [&](const char* k, float* field, float lo, float hi) -> bool {
            std::vector<double> vec;
            if (!readSceneDoubles(ev::getProperty(opts.get(), k), vec) || vec.size() < 3) return false;
            if (!std::isfinite(vec[0]) || !std::isfinite(vec[1]) || !std::isfinite(vec[2])) return false;
            for (size_t i = 0; i < 3; ++i) field[i] = std::clamp(static_cast<float>(vec[i]), lo, hi);
            return true;
        };
        auto readScalarOrRgb = [&](const char* k, float* field, float lo, float hi) {
            Value v = ev::getProperty(opts.get(), k);
            if (ev::isUndefined(v) || ev::isNull(v)) return;
            if (isNumericList(v)) { readRgb(k, field, lo, hi); return; }
            double d = ev::toDouble(v);
            if (std::isfinite(d)) std::fill(field, field + 3, std::clamp(static_cast<float>(d), lo, hi));
        };

        Value enV = ev::getProperty(opts.get(), "enabled");
        if (!ev::isUndefined(enV)) atmo.enabled = ev::toBool(enV);
        readRgb("rayleigh", atmo.rayleigh, 0.0f, 1e-2f);
        readOpt("rayleighScaleHeight", atmo.scaleHeightR, 1.0f, 1e6f);

        Value mieV = ev::getProperty(opts.get(), "mie");
        if (!ev::isUndefined(mieV) && !ev::isNull(mieV)) {
            if (ev::isNumber(mieV)) {
                double d = ev::toDouble(mieV);
                if (std::isfinite(d)) std::fill(atmo.mieScattering, atmo.mieScattering + 3,
                                                std::clamp(static_cast<float>(d), 0.0f, 1e-2f));
            } else {
                std::vector<double> mv;
                if (readSceneDoubles(mieV, mv)) {
                    if (!mv.empty() && std::isfinite(mv[0]))
                        std::fill(atmo.mieScattering, atmo.mieScattering + 3, std::clamp(static_cast<float>(mv[0]), 0.0f, 1e-2f));
                    if (mv.size() >= 2 && std::isfinite(mv[1]))
                        std::fill(atmo.mieG, atmo.mieG + 3, std::clamp(static_cast<float>(mv[1]), -0.999f, 0.999f));
                }
            }
        }

        readScalarOrRgb("mieG", atmo.mieG, -0.999f, 0.999f);
        readScalarOrRgb("mieScattering", atmo.mieScattering, 0.0f, 1e-2f);
        readScalarOrRgb("mieAbsorption", atmo.mieAbsorption, 0.0f, 1e-2f);
        readOpt("mieScaleHeight", atmo.scaleHeightM, 1.0f, 1e6f);

        Value turbV = ev::getProperty(opts.get(), "turbidity");
        if (!ev::isUndefined(turbV) && !ev::isNull(turbV)) {
            double turb = ev::toDouble(turbV);
            if (std::isfinite(turb) && turb > 0.0) {
                for (int k = 0; k < 3; ++k) {
                    atmo.mieScattering[k] *= static_cast<float>(turb);
                    atmo.mieAbsorption[k] *= static_cast<float>(turb);
                }
            }
        }

        readRgb("ozone", atmo.ozone, 0.0f, 1e-2f);
        readOpt("ozoneAltitude", atmo.ozoneCenter, 0.0f, 1e7f);
        readOpt("ozoneWidth", atmo.ozoneWidth, 1.0f, 1e7f);
        readRgb("groundAlbedo", atmo.groundAlbedo, 0.0f, 1.0f);
        if (const Value v = ev::getProperty(opts.get(), "groundWater"); !ev::isUndefined(v)) atmo.groundWater = ev::toBool(v);
        readOpt("planetRadius", atmo.planetRadius, 1.0f, 1e10f);
        readOpt("thickness", atmo.thickness, 1.0f, 1e9f);
        readOpt("seaLevel", atmo.seaLevel, -1e9f, 1e9f);

        std::vector<double> centerVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "planetCenter"), centerVec) && centerVec.size() >= 3 &&
            std::isfinite(centerVec[0]) && std::isfinite(centerVec[1]) && std::isfinite(centerVec[2])) {
            for (size_t k = 0; k < 3; ++k) atmo.center[k] = centerVec[k];
            atmo.centered = true;
        }

        Value sunDirV = ev::getProperty(opts.get(), "sunDirection");
        if (ev::isUndefined(sunDirV)) sunDirV = ev::getProperty(opts.get(), "sunPosition");
        std::vector<double> sdVec;
        if (readSceneDoubles(sunDirV, sdVec) && sdVec.size() >= 3 &&
            std::isfinite(sdVec[0]) && std::isfinite(sdVec[1]) && std::isfinite(sdVec[2])) {
            for (size_t k = 0; k < 3; ++k) atmo.sunDir[k] = std::clamp(static_cast<float>(sdVec[k]), -1.0f, 1.0f);
            atmo.sunDirExplicit = true;
        }

        Value sunColV = ev::getProperty(opts.get(), "sunColor");
        Value sunIntV = ev::getProperty(opts.get(), "sunIntensity");
        if (!ev::isUndefined(sunColV) || !ev::isUndefined(sunIntV)) {
            double c[3] = {1.0, 1.0, 1.0};
            std::vector<double> scVec;
            if (readSceneDoubles(sunColV, scVec) && scVec.size() >= 3) { c[0] = scVec[0]; c[1] = scVec[1]; c[2] = scVec[2]; }
            double k = (!ev::isUndefined(sunIntV) && !ev::isNull(sunIntV)) ? ev::toDouble(sunIntV) : 1.0;
            if (std::isfinite(c[0] * k) && std::isfinite(c[1] * k) && std::isfinite(c[2] * k)) {
                for (int i = 0; i < 3; ++i) atmo.sunColor[i] = std::clamp(static_cast<float>(c[i] * k), 0.0f, 1e12f);
                atmo.sunColorExplicit = true;
            }
        }
        readOpt("sunAngularRadius", atmo.sunAngularRadius, 1e-4f, 0.5f);
        readOpt("overcast", atmo.overcast, 0.0f, 1.0f);
        readOpt("cloudCover", atmo.cloudCover, 0.0f, 1.0f);

        std::vector<double> litVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "discLitFrom"), litVec) && litVec.size() >= 3) {
            const double n = std::sqrt(litVec[0] * litVec[0] + litVec[1] * litVec[1] + litVec[2] * litVec[2]);
            if (std::isfinite(n) && n > 1e-9)
                for (size_t k = 0; k < 3; ++k) atmo.discLitFrom[k] = static_cast<float>(litVec[k] / n);
        }
    }

    if (auto* g = unwrapSceneGraph(selfP.get())) g->setAtmosphere(atmo);
    return ev::undefined();
}

}  // namespace

void installSceneLightingMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("setToneMap", 1, sgSetToneMap);
    sg.rawMethod("setExposure", 1, sgSetExposure);
    sg.rawMethod("setAmbient", 3, sgSetAmbient);
    sg.rawMethod("setWind", 2, sgSetWind);
    sg.rawMethod("setWetness", 1, sgSetWetness);
    sg.rawMethod("setDrawn", 1, sgSetDrawn);
    sg.rawMethod("setClearView", 1, sgSetClearView);
    sg.rawMethod("setSnow", 2, sgSetSnow);
    sg.rawMethod("windAt", 3, sgWindAt);
    sg.rawMethod("wind", 0, sgWindState);
    sg.rawMethod("setFog", 1, sgSetFog);
    sg.rawMethod("setAtmosphere", 1, sgSetAtmosphere);
}

}  // namespace bro::bronze_host
