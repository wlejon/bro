// `bro.audio` world-acoustics bindings: SceneGraph & occupancy-grid binding,
// ray budget / gain tuning, and acoustics telemetry (`environment`,
// `reverbSend`, `raysCastLastFrame`, `activeReflectionTaps`, `meanOcclusion`).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_typed_array.h"
#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"
#include "engine/engine.h"
#include "engine/scene_audio_sync.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

const char* envName(engine::AcousticEnvironment e) {
    switch (e) {
    case engine::AcousticEnvironment::Interior: return "interior";
    case engine::AcousticEnvironment::StreetCanyon: return "street_canyon";
    default: return "open";
    }
}

bool readVec3(Value v, float out[3]) {
    if (!ev::isObject(v)) return false;
    ev::Persistent vp(v);
    out[0] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 0)));
    out[1] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 1)));
    out[2] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 2)));
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

} // namespace

void installWorldAudioAcousticsApi(ObjectBuilder& audioObj) {
    audioObj.def("bindScene", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::fromBool(false);
        if (auto* g = unwrapSceneGraph(a[0])) {
            engine::SceneAudioSync::setAcousticsScene(g->livenessToken());
            return ev::fromBool(true);
        }
        return ev::fromBool(false);
    });

    audioObj.def("unbindScene", 0, [](Value, std::span<const Value>) -> Value {
        engine::SceneAudioSync::clearAcousticsScene();
        return ev::undefined();
    });

    audioObj.def("setOccupancyGrid", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::fromBool(false);
        if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0])) {
            eng->worldAudio().acoustics().clearOccupancyGrid();
            return ev::fromBool(true);
        }
        if (!ev::isObject(a[0])) return ev::fromBool(false);
        ev::Persistent opts(a[0]);
        engine::AcousticOccupancyGrid g;
        if (!readVec3(ev::getProperty(opts.get(), "origin"), g.origin)) return ev::fromBool(false);
        Value vcs = ev::getProperty(opts.get(), "cellSize");
        if (!ev::isNumber(vcs)) return ev::fromBool(false);
        g.cellSize = static_cast<float>(ev::toDouble(vcs));
        Value vdims = ev::getProperty(opts.get(), "dims");
        if (!ev::isObject(vdims)) return ev::fromBool(false);
        ev::Persistent dims(vdims);
        for (uint32_t i = 0; i < 3; ++i) {
            g.dims[i] = static_cast<int>(ev::toDouble(ev::getElement(dims.get(), i)));
        }
        if (g.dims[0] <= 0 || g.dims[1] <= 0 || g.dims[2] <= 0) return ev::fromBool(false);
        const size_t need = static_cast<size_t>(g.dims[0]) * g.dims[1] * g.dims[2];
        g.cells.assign(need, 0);

        Value vdata = ev::getProperty(opts.get(), "data");
        if (auto info = ev::typedArrayInfo(vdata)) {
            const size_t n = std::min<size_t>(need, info.byteLength);
            for (size_t i = 0; i < n; ++i) g.cells[i] = info.data[i] != 0 ? 1 : 0;
        } else if (ev::isObject(vdata)) {
            ev::Persistent arr(vdata);
            const size_t n = std::min(need, static_cast<size_t>(
                std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length")))));
            for (size_t i = 0; i < n; ++i) {
                g.cells[i] = ev::toDouble(ev::getElement(arr.get(), static_cast<uint32_t>(i))) != 0.0 ? 1 : 0;
            }
        } else {
            return ev::fromBool(false);
        }
        eng->worldAudio().acoustics().setOccupancyGrid(g);
        return ev::fromBool(true);
    });

    audioObj.def("setAcoustics", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng || a.empty() || !ev::isObject(a[0])) return ev::undefined();
        ev::Persistent opts(a[0]);
        auto cfg = eng->worldAudio().acoustics().config();
        Value v;
        v = ev::getProperty(opts.get(), "enabled");
        if (ev::isBool(v)) cfg.enabled = ev::toBool(v);
        v = ev::getProperty(opts.get(), "rayBudget");
        if (ev::isNumber(v)) cfg.rayBudgetPerFrame = std::clamp(static_cast<int>(ev::toDouble(v)), 16, 1024);
        v = ev::getProperty(opts.get(), "reflectionGain");
        if (ev::isNumber(v)) cfg.reflectionGain = std::clamp(static_cast<float>(ev::toDouble(v)), 0.0f, 3.0f);
        v = ev::getProperty(opts.get(), "reverbGain");
        if (ev::isNumber(v)) cfg.reverbGain = std::clamp(static_cast<float>(ev::toDouble(v)), 0.0f, 3.0f);
        v = ev::getProperty(opts.get(), "maxReflectionDistance");
        if (ev::isNumber(v)) cfg.maxReflectionDistanceM = std::clamp(static_cast<float>(ev::toDouble(v)), 2.0f, 150.0f);
        eng->worldAudio().acoustics().setConfig(cfg);
        return ev::undefined();
    });

    audioObj.def("acousticsStats", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        ObjectBuilder o;
        if (eng) {
            const auto& s = eng->worldAudio().acoustics().stats();
            o.set("enabled", ev::fromBool(s.enabled));
            o.set("environment", ev::fromUtf8(envName(s.environment)));
            o.set("reverbSend", ev::fromDouble(static_cast<double>(s.reverbSend)));
            o.set("raysCastLastFrame", ev::fromDouble(static_cast<double>(s.raysCastLastFrame)));
            o.set("activeReflectionTaps", ev::fromDouble(static_cast<double>(s.activeReflectionTaps)));
            o.set("meanOcclusion", ev::fromDouble(static_cast<double>(s.meanOcclusion)));
        }
        return o.get();
    });
}

} // namespace bro::bronze_host
