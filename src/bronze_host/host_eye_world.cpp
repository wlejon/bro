// `bro.eye.world(scene, opts?)`: unified 4D physical-world perceptual critic.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_typed_array.h"
#include "eye/eye_world.h"
#include "scene/scene_graph.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host::eye_detail {

Value issueToJs(const eye::EyeIssue& iss);

namespace {

void setNumOrNull(ObjectBuilder& b, const char* key, double v) {
    if (std::isfinite(v)) b.set(key, ev::fromDouble(v));
    else b.set(key, ev::null());
}

bool readFloatSamples(Value v, std::vector<float>& out) {
    auto info = ev::typedArrayInfo(v);
    if (!info || !info.data || info.byteLength < 4 || info.elementKind != ev::elements::Float32) {
        return false;
    }
    const size_t count = info.byteLength / 4;
    out.resize(count);
    std::memcpy(out.data(), info.data, count * 4);
    return true;
}

} // namespace

Value jsEyeWorld(Value, std::span<const Value> a) {
    auto* eng = hostEngine();
    if (!eng) return ev::throwError("bro.eye.world is unavailable in Worker realms");

    scene::SceneGraph* graph = nullptr;
    if (!a.empty() && ev::isObject(a[0])) {
        if (void* raw = ev::handleData(a[0])) {
            auto* cell = static_cast<HostSceneGraphCell*>(raw);
            if (cell->tag == kHostSceneGraphTag) graph = cell->graph();
        }
    }
    if (!graph) {
        return ev::throwTypeError("bro.eye.world(scene, opts?) requires a live SceneGraph");
    }

    eye::EyeWorldOptions wopts;
    ev::Persistent stepFn;
    bool hasStepFn = false;

    if (a.size() >= 2 && ev::isObject(a[1])) {
        ev::Persistent opts(a[1]);
        Value v = ev::getProperty(opts.get(), "frames");
        if (v.isNumber() && std::isfinite(v.asNumber())) {
            wopts.frames = std::clamp(static_cast<int>(v.asNumber()), 1, 60);
        }
        v = ev::getProperty(opts.get(), "dtMs");
        if (v.isNumber() && std::isfinite(v.asNumber())) {
            wopts.dtMs = std::clamp(v.asNumber(), 1.0, 250.0);
        }
        v = ev::getProperty(opts.get(), "radiometry");
        if (v.isBool()) wopts.checkRadiometry = v.asBool();
        v = ev::getProperty(opts.get(), "reflections");
        if (v.isBool()) wopts.checkReflections = v.asBool();
        v = ev::getProperty(opts.get(), "audio");
        if (v.isBool()) wopts.checkAudio = v.asBool();

        Value sf = ev::getProperty(opts.get(), "step");
        if (ev::isFunction(sf)) {
            stepFn.set(sf);
            hasStepFn = true;
        }

        // Optional expected audio source world position: [x, y, z]
        Value ep = ev::getProperty(opts.get(), "expectedAudioPosition");
        if (ev::isObject(ep)) {
            ev::Persistent epr(ep);
            const double x = ev::toDouble(ev::getElement(epr.get(), 0));
            const double y = ev::toDouble(ev::getElement(epr.get(), 1));
            const double z = ev::toDouble(ev::getElement(epr.get(), 2));
            if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
                wopts.hasExpectedAudioPos = true;
                wopts.expectedAudioPos[0] = static_cast<float>(x);
                wopts.expectedAudioPos[1] = static_cast<float>(y);
                wopts.expectedAudioPos[2] = static_cast<float>(z);
            }
        }

        // Optional audio clip: { samples: Float32Array, sampleRate, channels? }
        Value ac = ev::getProperty(opts.get(), "audioClip");
        if (ev::isObject(ac)) {
            ev::Persistent acr(ac);
            Value sv = ev::getProperty(acr.get(), "samples");
            if (readFloatSamples(sv, wopts.audioSamples)) {
                Value sr = ev::getProperty(acr.get(), "sampleRate");
                Value ch = ev::getProperty(acr.get(), "channels");
                if (sr.isNumber() && sr.asNumber() > 0) {
                    wopts.audioSampleRate = static_cast<int>(std::lround(sr.asNumber()));
                }
                wopts.audioChannels = (ch.isNumber() && ch.asNumber() >= 2) ? 2 : 1;
            }
        }
    }

    if (hasStepFn) {
        wopts.onStep = [&](int frameIdx, double dtMs) {
            Value args[2] = {ev::fromDouble(static_cast<double>(frameIdx)), ev::fromDouble(dtMs)};
            (void)ev::call(stepFn.get(), ev::undefined(), args);
        };
    }

    const eye::EyeWorldResult r = eye::auditWorld(*graph, eng, wopts);

    ObjectBuilder o;
    o.set("ok", ev::fromBool(r.ok));
    o.set("score", ev::fromDouble(r.score));
    o.set("errorCount", ev::fromDouble(static_cast<double>(r.errorCount)));
    o.set("warningCount", ev::fromDouble(static_cast<double>(r.warningCount)));
    o.set("width", ev::fromDouble(static_cast<double>(r.width)));
    o.set("height", ev::fromDouble(static_cast<double>(r.height)));

    {
        ObjectBuilder rad;
        rad.set("analyzed", ev::fromBool(r.radiometry.analyzed));
        rad.set("skyRatio", ev::fromDouble(r.radiometry.skyRatio));
        rad.set("surfaceMeanL", ev::fromDouble(r.radiometry.surfaceMeanL));
        rad.set("unlitShadowFloor", ev::fromDouble(r.radiometry.unlitShadowFloor));
        rad.set("fireflyRatio", ev::fromDouble(r.radiometry.fireflyRatio));
        rad.set("enclosed", ev::fromBool(r.radiometry.enclosed));
        rad.set("lightLeakSuspected", ev::fromBool(r.radiometry.lightLeakSuspected));
        o.set("radiometry", rad.get());
    }
    {
        ObjectBuilder ref;
        ref.set("analyzed", ev::fromBool(r.reflections.analyzed));
        ref.set("glossyPixelShare", ev::fromDouble(r.reflections.glossyPixelShare));
        ref.set("plausibilityScore", ev::fromDouble(r.reflections.plausibilityScore));
        ref.set("screenEdgeSmearScore", ev::fromDouble(r.reflections.screenEdgeSmearScore));
        o.set("reflections", ref.get());
    }
    {
        ObjectBuilder tmp;
        tmp.set("analyzed", ev::fromBool(r.temporal.analyzed));
        tmp.set("framesCaptured", ev::fromDouble(static_cast<double>(r.temporal.framesCaptured)));
        tmp.set("maxCameraTravel", ev::fromDouble(r.temporal.maxCameraTravel));
        tmp.set("maxCameraTurnDeg", ev::fromDouble(r.temporal.maxCameraTurnDeg));
        tmp.set("staticSurfaceLumaChange", ev::fromDouble(r.temporal.staticSurfaceLumaChange));
        tmp.set("staticSurfaceLumaMovedShare", ev::fromDouble(r.temporal.staticSurfaceLumaMovedShare));
        tmp.set("normalStabilityDeg", ev::fromDouble(r.temporal.normalStabilityDeg));
        tmp.set("disocclusionShare", ev::fromDouble(r.temporal.disocclusionShare));
        tmp.set("flickerScore", ev::fromDouble(r.temporal.flickerScore));
        tmp.set("tileFlickerMax", ev::fromDouble(r.temporal.tileFlickerMax));
        tmp.set("tileFlickerP95", ev::fromDouble(r.temporal.tileFlickerP95));
        tmp.set("hotTileCount", ev::fromDouble(static_cast<double>(r.temporal.hotTileCount)));
        tmp.set("worstTileRect", makeHostRectValue(r.temporal.worstTileRect.x, r.temporal.worstTileRect.y,
                                                   r.temporal.worstTileRect.w, r.temporal.worstTileRect.h));
        o.set("temporal", tmp.get());
    }
    {
        ObjectBuilder av;
        av.set("analyzed", ev::fromBool(r.audiovisual.analyzed));
        av.set("environment", ev::fromUtf8(r.audiovisual.environment));
        av.set("reverbSend", ev::fromDouble(r.audiovisual.reverbSend));
        av.set("roofShelter", ev::fromDouble(r.audiovisual.roofShelter));
        av.set("activeSpatialSources", ev::fromDouble(static_cast<double>(r.audiovisual.activeSpatialSources)));
        av.set("enclosureMatch", ev::fromBool(r.audiovisual.enclosureMatch));
        av.set("occlusionMatch", ev::fromBool(r.audiovisual.occlusionMatch));
        av.set("azimuthTested", ev::fromBool(r.audiovisual.azimuthTested));
        av.set("azimuthMatch", ev::fromBool(r.audiovisual.azimuthMatch));
        setNumOrNull(av, "expectedAzimuthDeg", r.audiovisual.expectedAzimuthDeg);
        setNumOrNull(av, "measuredAzimuthDeg", r.audiovisual.measuredAzimuthDeg);
        av.set("iacc", ev::fromDouble(r.audiovisual.iacc));
        av.set("ildDb", ev::fromDouble(r.audiovisual.ildDb));
        av.set("itdSec", ev::fromDouble(r.audiovisual.itdSec));
        av.set("alignedCentroidHz", ev::fromDouble(r.audiovisual.alignedCentroidHz));
        setNumOrNull(av, "avSyncOffsetMs", r.audiovisual.avSyncOffsetMs);
        o.set("audiovisual", av.get());
    }
    o.set("issues", hostArrayOf(r.issues.size(), [&](size_t i) { return issueToJs(r.issues[i]); }));
    return o.get();
}

} // namespace bro::bronze_host::eye_detail
