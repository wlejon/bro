// `bro.audio` world-audio bindings: physical materials, emitters, dynamics
// bridge (World & Solid), budgeting/stats, and deterministic capture & replay.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_voxeldag_internal.h"
#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_bind.h"
#include "embed/embed_typed_array.h"
#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "engine/audio_materials.h"
#include "engine/audio_replay.h"
#include "engine/audio_timeline.h"
#include "engine/engine.h"
#include "scene/nodes/voxel_world_node.h"

#include <broaudio/engine.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

engine::Engine* requireEngine() { return hostEngine(); }

dynamics::BodyShape parseBodyShape(Value v) {
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s == "slab") return dynamics::BodyShape::Slab;
        if (s == "rod") return dynamics::BodyShape::Rod;
        if (s == "sphere") return dynamics::BodyShape::Sphere;
        if (s == "capsule") return dynamics::BodyShape::Capsule;
        if (s == "mesh") return dynamics::BodyShape::Mesh;
    }
    return dynamics::BodyShape::Box;
}

std::string bodyShapeName(dynamics::BodyShape s) {
    switch (s) {
    case dynamics::BodyShape::Slab: return "slab";
    case dynamics::BodyShape::Rod: return "rod";
    case dynamics::BodyShape::Sphere: return "sphere";
    case dynamics::BodyShape::Capsule: return "capsule";
    case dynamics::BodyShape::Mesh: return "mesh";
    default: return "box";
    }
}

engine::AudioExciteKind parseExciteKind(Value v) {
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s == "slide" || s == "scrape") return engine::AudioExciteKind::Slide;
        if (s == "roll") return engine::AudioExciteKind::Roll;
        if (s == "fracture" || s == "break") return engine::AudioExciteKind::Fracture;
        if (s == "blast") return engine::AudioExciteKind::Blast;
        return engine::AudioExciteKind::Impact;
    }
    if (ev::isNumber(v)) {
        const int k = std::clamp(static_cast<int>(ev::toDouble(v)), 0, 4);
        return static_cast<engine::AudioExciteKind>(k);
    }
    return engine::AudioExciteKind::Impact;
}

std::string exciteKindName(engine::AudioExciteKind k) {
    switch (k) {
    case engine::AudioExciteKind::Slide: return "slide";
    case engine::AudioExciteKind::Roll: return "roll";
    case engine::AudioExciteKind::Fracture: return "fracture";
    case engine::AudioExciteKind::Blast: return "blast";
    default: return "impact";
    }
}

bool readVec3Opt(Value v, float out[3]) {
    if (!ev::isObject(v)) return false;
    ev::Persistent vp(v);
    out[0] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 0)));
    out[1] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 1)));
    out[2] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 2)));
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

Value makeVec3Array(const float v[3]) {
    ev::Persistent arr(ev::makeArray(3));
    for (uint32_t i = 0; i < 3; ++i) {
        arr.set(ev::setElement(arr.get(), i, ev::fromDouble(static_cast<double>(v[i]))));
    }
    return arr.get();
}

struct AudioEmitterHandle {
    uint32_t id = 0;

    double idGet() const noexcept { return static_cast<double>(id); }
    double occlusion() const noexcept {
        auto* eng = requireEngine();
        return eng ? static_cast<double>(eng->worldAudio().emitterOcclusion(id)) : 0.0;
    }
    double reverbSend() const noexcept {
        auto* eng = requireEngine();
        return eng ? static_cast<double>(eng->worldAudio().emitterReverbSend(id)) : 0.0;
    }
    void destroy() noexcept {
        if (auto* eng = requireEngine()) eng->worldAudio().destroyEmitter(id);
    }
};

HostClass g_audioEmitterClass;

AudioEmitterHandle* unwrapEmitter(Value self) {
    return static_cast<AudioEmitterHandle*>(g_audioEmitterClass.unwrap(self));
}

void decorateAudioEmitter(ObjectBuilder& proto) {
    proto.def("excite", 3, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapEmitter(self);
        auto* eng = requireEngine();
        if (!h || !eng || a.size() < 2) return ev::undefined();
        engine::EmitterExciteInput in;
        in.kind = parseExciteKind(a[0]);
        in.magnitude = static_cast<float>(ev::toDouble(a[1]));
        if (a.size() >= 3 && ev::isObject(a[2])) {
            ev::Persistent opts(a[2]);
            Value vt = ev::getProperty(opts.get(), "simTime");
            if (ev::isNumber(vt)) in.simTime = ev::toDouble(vt);
            Value vh = ev::getProperty(opts.get(), "contactHardness");
            if (ev::isNumber(vh)) in.contactHardness = static_cast<float>(ev::toDouble(vh));
            Value vm = ev::getProperty(opts.get(), "strikerMaterial");
            if (ev::isString(vm)) {
                in.partnerMaterialId = eng->worldAudio().materials().findOrDefault(ev::toUtf8(vm));
            }
            Value vs = ev::getProperty(opts.get(), "speed");
            if (ev::isNumber(vs)) in.impactSpeed = static_cast<float>(std::max(0.0, ev::toDouble(vs)));
            Value vp = ev::getProperty(opts.get(), "point");
            if (readVec3Opt(vp, in.point)) in.hasPoint = true;
        }
        eng->worldAudio().exciteEmitter(h->id, in);
        return ev::undefined();
    });
    proto.def("setPose", 2, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapEmitter(self);
        auto* eng = requireEngine();
        if (!h || !eng || a.empty()) return ev::undefined();
        float pos[3] = {0, 0, 0}, vel[3] = {0, 0, 0};
        if (readVec3Opt(a[0], pos)) {
            if (a.size() >= 2) readVec3Opt(a[1], vel);
            eng->worldAudio().setEmitterPose(h->id, pos, vel);
        }
        return ev::undefined();
    });
    proto.def("setMaterial", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapEmitter(self);
        auto* eng = requireEngine();
        if (h && eng && !a.empty() && ev::isString(a[0])) {
            eng->worldAudio().setEmitterMaterial(h->id, ev::toUtf8(a[0]));
        }
        return ev::undefined();
    });
    proto.def("setGeometry", 3, [](Value self, std::span<const Value> a) -> Value {
        auto* h = unwrapEmitter(self);
        auto* eng = requireEngine();
        if (!h || !eng || a.empty()) return ev::undefined();
        const float sz = static_cast<float>(ev::toDouble(a[0]));
        const auto sh = a.size() >= 2 ? parseBodyShape(a[1]) : dynamics::BodyShape::Box;
        const bool hasMass = a.size() >= 3 && ev::isNumber(a[2]);
        const float mass = hasMass ? static_cast<float>(ev::toDouble(a[2])) : 1.0f;
        eng->worldAudio().setEmitterGeometry(h->id, sz, sh, mass, hasMass);
        return ev::undefined();
    });
}

Value makeEmitterHandle(uint32_t emitterId) {
    auto h = std::make_unique<AudioEmitterHandle>();
    h->id = emitterId;
    return g_audioEmitterClass.createInstance(std::move(h));
}

} // namespace

void installWorldAudioEmittersApi(ObjectBuilder& audioObj) {
    ev::bindClass<AudioEmitterHandle, &g_audioEmitterClass>(g_audioEmitterClass, "AudioEmitter")
        .prop<&AudioEmitterHandle::idGet>("id")
        .method<&AudioEmitterHandle::occlusion>("occlusion")
        .method<&AudioEmitterHandle::reverbSend>("reverbSend")
        .method<&AudioEmitterHandle::destroy>("destroy")
        .decorate(decorateAudioEmitter)
        .install();
    audioObj.def("registerMaterial", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.size() < 2 || !ev::isString(a[0]) || !ev::isObject(a[1])) return ev::fromDouble(-1);
        const std::string name = ev::toUtf8(a[0]);
        ev::Persistent obj(a[1]);
        auto& lib = eng->worldAudio().materials();
        engine::AudioMaterialDesc desc = lib.get(0);
        Value vBase = ev::getProperty(obj.get(), "base");
        if (ev::isString(vBase)) desc = lib.get(lib.findOrDefault(ev::toUtf8(vBase)));
        desc.name = name;
        auto num = [&](const char* k, float& dst) {
            Value v = ev::getProperty(obj.get(), k);
            if (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) dst = static_cast<float>(ev::toDouble(v));
        };
        num("hardness", desc.hardness);
        num("density", desc.density);
        num("baseFreqHz", desc.baseFreqHz);
        num("damping", desc.damping);
        num("loudnessDb", desc.loudnessDb);
        num("modalWeight", desc.modalWeight);
        num("transientWeight", desc.transientWeight);
        num("transientCutoffHz", desc.transientCutoffHz);
        num("scrapeCutoffHz", desc.scrapeCutoffHz);
        num("scrapeQ", desc.scrapeQ);
        num("rollCutoffHz", desc.rollCutoffHz);
        num("fractureCutoffHz", desc.fractureCutoffHz);
        num("nonlinearity", desc.nonlinearity);
        num("crackleRateHz", desc.crackleRateHz);
        num("youngPa", desc.youngPa);
        num("stopWeight", desc.stopWeight);
        num("yieldPa", desc.yieldPa);
        Value vArch = ev::getProperty(obj.get(), "archetype");
        if (ev::isString(vArch)) {
            const std::string as = ev::toUtf8(vArch);
            if (as == "masonry") desc.archetype = engine::AudioMaterialArchetype::Masonry;
            else if (as == "sheet") desc.archetype = engine::AudioMaterialArchetype::Sheet;
            else if (as == "brittle") desc.archetype = engine::AudioMaterialArchetype::Brittle;
            else if (as == "modal") desc.archetype = engine::AudioMaterialArchetype::Modal;
        }
        const uint16_t id = lib.registerMaterial(desc);
        return ev::fromDouble(static_cast<double>(id));
    });

    audioObj.def("setSpatialMode", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.empty() || !ev::isString(a[0])) return ev::undefined();
        const std::string m = ev::toUtf8(a[0]);
        const bool hrtf = (m == "hrtf" || m == "HRTF");
        eng->worldAudio().setSpatialHrtf(hrtf, eng->audioEngine());
        return ev::undefined();
    });

    audioObj.def("getSpatialMode", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = requireEngine();
        const bool hrtf = eng ? eng->worldAudio().spatialHrtf() : true;
        return ev::fromUtf8(hrtf ? "hrtf" : "head_shadow");
    });

    audioObj.def("materials", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = requireEngine();
        if (!eng) return ev::makeArray(0);
        const auto names = eng->worldAudio().materials().names();
        ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(names.size())));
        for (uint32_t i = 0; i < names.size(); ++i) {
            arr.set(ev::setElement(arr.get(), i, ev::fromUtf8(names[i])));
        }
        return arr.get();
    });

    audioObj.def("createEmitter", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng) return ev::null();
        engine::EmitterDesc desc;
        if (!a.empty() && ev::isObject(a[0])) {
            ev::Persistent opts(a[0]);
            Value vm = ev::getProperty(opts.get(), "material");
            if (ev::isString(vm)) desc.material = ev::toUtf8(vm);
            Value vsz = ev::getProperty(opts.get(), "size");
            if (ev::isNumber(vsz)) desc.sizeMetres = static_cast<float>(ev::toDouble(vsz));
            Value vmass = ev::getProperty(opts.get(), "mass");
            if (ev::isNumber(vmass)) {
                desc.massKg = static_cast<float>(ev::toDouble(vmass));
                desc.explicitMass = true;
            }
            desc.shape = parseBodyShape(ev::getProperty(opts.get(), "shape"));
            readVec3Opt(ev::getProperty(opts.get(), "position"), desc.position);
            readVec3Opt(ev::getProperty(opts.get(), "velocity"), desc.velocity);
            Value vc = ev::getProperty(opts.get(), "clock");
            if (ev::isNumber(vc)) desc.clockId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(vc)));
        }
        const uint32_t id = eng->worldAudio().createEmitter(desc);
        return makeEmitterHandle(id);
    });

    audioObj.def("bindWorld", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.empty()) return ev::fromBool(false);
        auto* w = dynamics_detail::worldOfValue(a[0]);
        if (!w) return ev::fromBool(false);
        uint32_t clockId = engine::AudioTimeline::kEngineClockId;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            Value vc = ev::getProperty(a[1], "clock");
            if (ev::isNumber(vc)) clockId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(vc)));
        }
        eng->worldAudio().dynamicsBridge().bindWorld(w, clockId);
        return ev::fromBool(true);
    });

    audioObj.def("unbindWorld", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (eng && !a.empty()) {
            if (auto* w = dynamics_detail::worldOfValue(a[0])) {
                auto& wa = eng->worldAudio();
                wa.dynamicsBridge().unbindWorld(&wa, w);
            }
        }
        return ev::undefined();
    });

    audioObj.def("setBodyMaterial", 3, [](Value, std::span<const Value> a) -> Value {
        if (a.size() < 3 || !ev::isString(a[2])) return ev::undefined();
        const uint32_t bodyId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[1])));
        const std::string mat = ev::toUtf8(a[2]);
        if (auto* w = dynamics_detail::worldOfValue(a[0])) {
            w->setBodyMaterial(bodyId, mat);
        }
        return ev::undefined();
    });

    audioObj.def("setStructureMaterial", 2, [](Value, std::span<const Value> a) -> Value {
        if (a.size() < 2 || !ev::isString(a[1])) return ev::undefined();
        if (auto* st = dynamics_detail::structureOfValue(a[0])) {
            st->setMaterial(ev::toUtf8(a[1]));
        }
        return ev::undefined();
    });

    audioObj.def("setBudget", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.empty() || !ev::isObject(a[0])) return ev::undefined();
        ev::Persistent opts(a[0]);
        auto cfg = eng->worldAudio().budget();
        Value v;
        v = ev::getProperty(opts.get(), "maxVoices");
        if (ev::isNumber(v)) cfg.maxRealVoices = static_cast<int>(ev::toDouble(v));
        v = ev::getProperty(opts.get(), "maxClusters");
        if (ev::isNumber(v)) cfg.maxClusterVoices = static_cast<int>(ev::toDouble(v));
        v = ev::getProperty(opts.get(), "cpuShare");
        if (ev::isNumber(v)) cfg.cpuBudgetShare = static_cast<float>(ev::toDouble(v));
        v = ev::getProperty(opts.get(), "clusterCellSize");
        if (ev::isNumber(v)) cfg.clusterCellSize = static_cast<float>(ev::toDouble(v));
        v = ev::getProperty(opts.get(), "clusterDistance");
        if (ev::isNumber(v)) cfg.clusterDistanceM = static_cast<float>(ev::toDouble(v));
        v = ev::getProperty(opts.get(), "maxDistance");
        if (ev::isNumber(v)) cfg.maxAudibleDistanceM = static_cast<float>(ev::toDouble(v));
        eng->worldAudio().setBudget(cfg);
        return ev::undefined();
    });

    audioObj.def("setListener", 4, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.empty()) return ev::undefined();
        float pos[3] = {0, 0, 0}, fwd[3] = {0, 0, -1}, up[3] = {0, 1, 0}, vel[3] = {0, 0, 0};
        if (!readVec3Opt(a[0], pos)) return ev::undefined();
        if (a.size() >= 2) readVec3Opt(a[1], fwd);
        if (a.size() >= 3) readVec3Opt(a[2], up);
        if (a.size() >= 4) readVec3Opt(a[3], vel);
        eng->worldAudio().setListenerPose(pos, fwd, up, vel);
        if (auto* ae = eng->audioEngine()) {
            ae->setListenerPosition(pos[0], pos[1], pos[2]);
            ae->setListenerOrientation(fwd[0], fwd[1], fwd[2], up[0], up[1], up[2]);
            ae->setListenerVelocity(vel[0], vel[1], vel[2]);
        }
        return ev::undefined();
    });

    audioObj.def("stats", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = requireEngine();
        ObjectBuilder o;
        if (eng) {
            const auto s = eng->worldAudio().stats();
            o.set("activeVoices", ev::fromDouble(static_cast<double>(s.activeVoices)));
            o.set("virtualEmitters", ev::fromDouble(static_cast<double>(s.virtualEmitters)));
            o.set("clusteredVoices", ev::fromDouble(static_cast<double>(s.clusteredVoices)));
            o.set("totalEmitters", ev::fromDouble(static_cast<double>(s.totalEmitters)));
            o.set("droppedExcitations", ev::fromDouble(static_cast<double>(s.droppedExcitations)));
            o.set("pooledSlots", ev::fromDouble(static_cast<double>(s.pooledSlots)));
            o.set("promotedFromVirtual", ev::fromDouble(static_cast<double>(s.promotedFromVirtual)));
            o.set("estimatedCpuLoad", ev::fromDouble(s.estimatedCpuLoad));
            ObjectBuilder buses;
            buses.set("impacts", ev::fromDouble(static_cast<double>(s.busImpacts)));
            buses.set("continuous", ev::fromDouble(static_cast<double>(s.busContinuous)));
            buses.set("fracture", ev::fromDouble(static_cast<double>(s.busFracture)));
            buses.set("clusters", ev::fromDouble(static_cast<double>(s.busClusters)));
            buses.set("reverb", ev::fromDouble(static_cast<double>(s.busReverb)));
            o.set("buses", buses.get());
        }
        return o.get();
    });

    audioObj.def("startCapture", 0, [](Value, std::span<const Value>) -> Value {
        if (auto* eng = requireEngine()) {
            eng->worldAudio().startCapture(eng->clock().now() * 1e-3);
        }
        return ev::undefined();
    });

    audioObj.def("stopCapture", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = requireEngine();
        ObjectBuilder o;
        if (!eng) return o.get();
        const auto cap = eng->worldAudio().stopCapture();
        const auto& mats = eng->worldAudio().materials();
        o.set("startSimTime", ev::fromDouble(cap.startSimTime));
        o.set("listener", makeVec3Array(cap.listenerPos));
        ev::Persistent evs(ev::makeArray(static_cast<uint32_t>(cap.events.size())));
        for (uint32_t i = 0; i < cap.events.size(); ++i) {
            const auto& e = cap.events[i];
            ObjectBuilder eo;
            eo.set("simTime", ev::fromDouble(e.simTime));
            eo.set("emitterId", ev::fromDouble(static_cast<double>(e.emitterId)));
            eo.set("material", ev::fromUtf8(mats.get(e.materialId).name));
            eo.set("shape", ev::fromUtf8(bodyShapeName(e.shape)));
            eo.set("kind", ev::fromUtf8(exciteKindName(e.kind)));
            eo.set("size", ev::fromDouble(static_cast<double>(e.sizeMetres)));
            eo.set("mass", ev::fromDouble(static_cast<double>(e.massKg)));
            eo.set("explicitMass", ev::fromBool(e.explicitMass));
            eo.set("magnitude", ev::fromDouble(static_cast<double>(e.magnitude)));
            eo.set("contactHardness", ev::fromDouble(static_cast<double>(e.contactHardness)));
            if (e.partnerMaterialId < mats.count()) {
                eo.set("strikerMaterial", ev::fromUtf8(mats.get(e.partnerMaterialId).name));
            }
            if (e.impactSpeed > 0.0f) {
                eo.set("speed", ev::fromDouble(static_cast<double>(e.impactSpeed)));
            }
            eo.set("position", makeVec3Array(e.position));
            evs.set(ev::setElement(evs.get(), i, eo.get()));
        }
        o.set("events", evs.get());
        return o.get();
    });

    audioObj.def("renderReplay", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.empty() || !ev::isObject(a[0])) return ev::null();
        ev::Persistent capObj(a[0]);
        auto& lib = eng->worldAudio().materials();
        engine::ReplayCapture cap;
        Value vStart = ev::getProperty(capObj.get(), "startSimTime");
        if (ev::isNumber(vStart)) cap.startSimTime = ev::toDouble(vStart);
        readVec3Opt(ev::getProperty(capObj.get(), "listener"), cap.listenerPos);
        Value vEvs = ev::getProperty(capObj.get(), "events");
        if (ev::isObject(vEvs)) {
            ev::Persistent evArr(vEvs);
            const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(evArr.get(), "length"))));
            cap.events.reserve(n);
            for (uint32_t i = 0; i < n; ++i) {
                ev::Persistent item(ev::getElement(evArr.get(), i));
                if (!ev::isObject(item.get())) continue;
                engine::RecordedExcitation r;
                r.simTime = ev::toDouble(ev::getProperty(item.get(), "simTime"));
                r.emitterId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(item.get(), "emitterId"))));
                Value vm = ev::getProperty(item.get(), "material");
                if (ev::isString(vm)) r.materialId = lib.findOrDefault(ev::toUtf8(vm));
                r.shape = parseBodyShape(ev::getProperty(item.get(), "shape"));
                r.kind = parseExciteKind(ev::getProperty(item.get(), "kind"));
                Value vsz = ev::getProperty(item.get(), "size");
                if (ev::isNumber(vsz)) r.sizeMetres = static_cast<float>(ev::toDouble(vsz));
                Value vmass = ev::getProperty(item.get(), "mass");
                if (ev::isNumber(vmass)) {
                    r.massKg = static_cast<float>(ev::toDouble(vmass));
                    Value vex = ev::getProperty(item.get(), "explicitMass");
                    r.explicitMass = ev::isBool(vex) ? ev::toBool(vex) : (r.massKg != 1.0f);
                }
                Value vsm = ev::getProperty(item.get(), "strikerMaterial");
                if (ev::isString(vsm)) r.partnerMaterialId = lib.findOrDefault(ev::toUtf8(vsm));
                Value vspd = ev::getProperty(item.get(), "speed");
                if (ev::isNumber(vspd)) r.impactSpeed = static_cast<float>(std::max(0.0, ev::toDouble(vspd)));
                r.magnitude = static_cast<float>(ev::toDouble(ev::getProperty(item.get(), "magnitude")));
                Value vh = ev::getProperty(item.get(), "contactHardness");
                if (ev::isNumber(vh)) r.contactHardness = static_cast<float>(ev::toDouble(vh));
                readVec3Opt(ev::getProperty(item.get(), "position"), r.position);
                cap.events.push_back(r);
            }
        }
        engine::ReplayRenderOptions ro;
        {
            float lp[3], lf[3], lu[3];
            eng->worldAudio().listenerPose(lp, lf, lu);
            for (int k = 0; k < 3; ++k) {
                ro.listenerFwd[k] = lf[k];
                ro.listenerUp[k] = lu[k];
            }
        }
        ro.worldAudio = &eng->worldAudio();
        if (a.size() >= 2 && ev::isObject(a[1])) {
            ev::Persistent opts(a[1]);
            Value v = ev::getProperty(opts.get(), "duration");
            if (ev::isNumber(v)) ro.durationSec = ev::toDouble(v);
            v = ev::getProperty(opts.get(), "sampleRate");
            if (ev::isNumber(v)) ro.sampleRate = static_cast<int>(ev::toDouble(v));
            v = ev::getProperty(opts.get(), "speedOfSound");
            if (ev::isNumber(v)) ro.speedOfSound = static_cast<float>(ev::toDouble(v));
            v = ev::getProperty(opts.get(), "refDistance");
            if (ev::isNumber(v)) ro.refDistance = static_cast<float>(ev::toDouble(v));
            v = ev::getProperty(opts.get(), "compiled");
            if (ev::isBool(v)) ro.compiled = ev::toBool(v);
            v = ev::getProperty(opts.get(), "stereo");
            if (ev::isBool(v) && ev::toBool(v)) ro.channels = 2;
            v = ev::getProperty(opts.get(), "channels");
            if (ev::isNumber(v)) ro.channels = static_cast<int>(ev::toDouble(v)) >= 2 ? 2 : 1;
            v = ev::getProperty(opts.get(), "acoustics");
            if (ev::isBool(v)) ro.acoustics = ev::toBool(v);
            v = ev::getProperty(opts.get(), "quality");
            if (ev::isString(v)) {
                const std::string q = ev::toUtf8(v);
                if (q == "film") ro.quality = engine::ReplayQualityMode::Film;
                else if (q == "realtime") ro.quality = engine::ReplayQualityMode::Realtime;
                else ro.quality = engine::ReplayQualityMode::Auto;
            }
            if (readVec3Opt(ev::getProperty(opts.get(), "listener"), ro.listenerPos)) {
                ro.useListenerOverride = true;
            }
            readVec3Opt(ev::getProperty(opts.get(), "listenerForward"), ro.listenerFwd);
            readVec3Opt(ev::getProperty(opts.get(), "listenerUp"), ro.listenerUp);
        }
        const std::vector<float> pcm = engine::renderExcitationReplay(lib, cap, ro);
        ev::Persistent samples(ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(pcm.size())));
        if (!pcm.empty()) {
            ev::fillTypedArray(samples.get(), {reinterpret_cast<const uint8_t*>(pcm.data()),
                                               pcm.size() * sizeof(float)});
        }
        ObjectBuilder out;
        out.set("samples", samples.get());
        out.set("sampleRate", ev::fromDouble(static_cast<double>(ro.sampleRate)));
        out.set("channels", ev::fromDouble(static_cast<double>(ro.channels)));
        return out.get();
    });

    audioObj.def("bindVoxelWorld", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng || a.empty()) return ev::throwTypeError("bro.audio.bindVoxelWorld(voxelWorldOrNode, opts?): VoxelWorld required");
        scene::VoxelWorldNode* vw = nullptr;
        std::weak_ptr<scene::SceneGraph::LivenessToken> weakTok;
        if (auto* wh = static_cast<voxeldag_detail::WorldHandle*>(voxeldag_detail::g_worldClass.unwrap(a[0]))) {
            weakTok = wh->token;
            if (auto tok = wh->token.lock(); tok && tok->graph) {
                if (auto* n = tok->graph->findById(wh->nodeId); n && n->type() == scene::SceneNode::Type::VoxelWorld) {
                    vw = static_cast<scene::VoxelWorldNode*>(n);
                }
            }
        } else if (auto* cell = unwrapSceneNodeCell(a[0])) {
            weakTok = cell->token;
            if (auto* n = cell->node(); n && n->type() == scene::SceneNode::Type::VoxelWorld) {
                vw = static_cast<scene::VoxelWorldNode*>(n);
            }
        }
        if (!vw) {
            return ev::throwTypeError("bro.audio.bindVoxelWorld: arg 0 must be a VoxelWorld or VoxelWorldNode");
        }
        std::string material = "stone";
        float gain = 1.0f;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            ev::Persistent opts(a[1]);
            Value mv = ev::getProperty(opts.get(), "material");
            if (ev::isString(mv)) material = ev::toUtf8(mv);
            Value gv = ev::getProperty(opts.get(), "gain");
            if (ev::isNumber(gv)) gain = std::clamp(static_cast<float>(ev::toDouble(gv)), 0.05f, 4.0f);
        }

        const uint32_t nodeId = vw->id();
        auto eventCount = std::make_shared<uint32_t>(0);

        const uint32_t lid = vw->addEditListener(
            [eng, material, gain, eventCount](uint32_t, const float wp[3], float cellSizeM, bool isCarve) {
                auto& wa = eng->worldAudio();
                engine::EmitterDesc desc;
                desc.material = material;
                desc.shape = dynamics::BodyShape::Box;
                desc.sizeMetres = std::clamp(cellSizeM, 0.25f, 4.0f);
                desc.massKg = std::clamp(cellSizeM * cellSizeM * cellSizeM * 2200.0f, 1.0f, 5000.0f);
                desc.explicitMass = true;
                desc.autoPrune = true;
                desc.position[0] = wp[0]; desc.position[1] = wp[1]; desc.position[2] = wp[2];
                const uint32_t eid = wa.createEmitter(desc);
                engine::EmitterExciteInput inp;
                inp.kind = isCarve ? engine::AudioExciteKind::Fracture : engine::AudioExciteKind::Impact;
                inp.magnitude = std::clamp((isCarve ? 0.9f : 0.65f) * gain, 0.05f, 3.0f);
                inp.contactHardness = 0.85f;
                wa.exciteEmitter(eid, inp);
                ++(*eventCount);
            });

        ObjectBuilder handle;
        handle.set("listenerId", ev::fromDouble(static_cast<double>(lid)));
        handle.def("count", 0, [eventCount](Value, std::span<const Value>) -> Value {
            return ev::fromDouble(static_cast<double>(*eventCount));
        });
        handle.def("unbind", 0, [weakTok, nodeId, lid](Value, std::span<const Value>) -> Value {
            if (auto t = weakTok.lock(); t && t->graph) {
                if (auto* n = t->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::VoxelWorld) {
                    static_cast<scene::VoxelWorldNode*>(n)->removeEditListener(lid);
                }
            }
            return ev::undefined();
        });
        return handle.get();
    });
}

} // namespace bro::bronze_host
