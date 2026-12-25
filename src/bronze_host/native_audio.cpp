// `bro.audio` engine-level bindings: AV-sync timeline, registered sim draw
// clocks, sync trace & histograms (extended in later stages with materials,
// emitters, dynamics integration, GPU excitation streams, acoustics & replay).

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_media_devices.h"
#include "bronze_host/host_runtime.h"
#include "engine/audio_timeline.h"
#include "engine/engine.h"
#include "util/time.h"

#include <broaudio/engine.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

void installWorldAudioEmittersApi(ObjectBuilder& audioObj);
void installWorldAudioGpuApi(ObjectBuilder& audioObj);
void installWorldAudioAcousticsApi(ObjectBuilder& audioObj);
void installAudioOutputApi(ObjectBuilder& audioObj);
void installAudioCaptionsApi(ObjectBuilder& audioObj);
void installAudioCaptionsProps(ev::Value audioRoot);

namespace {

Value makeHistogramValue(const engine::LatencyHistogram& h) {
    ObjectBuilder o;
    o.set("total", ev::fromDouble(static_cast<double>(h.total)));
    o.set("meanMs", ev::fromDouble(h.meanMs()));
    o.set("maxMs", ev::fromDouble(h.maxMs));
    ev::Persistent buckets(ev::makeArray(static_cast<uint32_t>(engine::LatencyHistogram::kBuckets)));
    for (uint32_t i = 0; i < engine::LatencyHistogram::kBuckets; ++i) {
        buckets.set(ev::setElement(buckets.get(), i, ev::fromDouble(static_cast<double>(h.counts[i]))));
    }
    o.set("buckets", buckets.get());
    return o.get();
}

engine::Engine* requireEngine() {
    return hostEngine();
}

} // namespace

void installWorldAudioApi() {
    ev::GlobalValue broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return;
    ev::Persistent broObj(broG.value);
    Value existing = ev::getProperty(broObj.get(), "audio");
    ObjectBuilder audioObj = ev::isObject(existing) ? ObjectBuilder(existing) : ObjectBuilder();

    audioObj.def("registerClock", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng) return ev::fromDouble(0.0);
        std::string name = (!a.empty() && !ev::isUndefined(a[0])) ? ev::toUtf8(a[0]) : "";
        double simLead = 0.0;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            Value v = ev::getProperty(a[1], "simLead");
            if (!ev::isUndefined(v)) simLead = ev::toDouble(v);
        } else if (a.size() >= 2 && ev::isNumber(a[1])) {
            simLead = ev::toDouble(a[1]);
        }
        const uint32_t id = eng->audioTimeline().registerDrawClock(name, simLead);
        return ev::fromDouble(static_cast<double>(id));
    });

    audioObj.def("unregisterClock", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (eng && !a.empty()) {
            const uint32_t id = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
            eng->audioTimeline().unregisterDrawClock(id);
        }
        return ev::undefined();
    });

    audioObj.def("setClockTime", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (eng && a.size() >= 2) {
            const uint32_t id = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
            const double t = ev::toDouble(a[1]);
            eng->audioTimeline().setDrawClockTime(id, t, util::currentTimeMs(), 0);
        }
        return ev::undefined();
    });

    audioObj.def("setClockLead", 2, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (eng && a.size() >= 2) {
            const uint32_t id = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
            eng->audioTimeline().setDrawClockLead(id, ev::toDouble(a[1]));
        }
        return ev::undefined();
    });

    audioObj.def("clocks", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = requireEngine();
        if (!eng) return ev::makeArray(0);
        const auto list = eng->audioTimeline().clocks();
        ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(list.size())));
        for (uint32_t i = 0; i < list.size(); ++i) {
            ObjectBuilder c;
            c.set("id", ev::fromDouble(static_cast<double>(list[i].id)));
            c.set("name", ev::fromUtf8(list[i].name));
            c.set("simTime", ev::fromDouble(list[i].simTimeSec));
            c.set("simLead", ev::fromDouble(list[i].simLeadSec));
            arr.set(ev::setElement(arr.get(), i, c.get()));
        }
        return arr.get();
    });

    audioObj.def("scheduleTime", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng) return ev::null();
        uint32_t clockId = engine::AudioTimeline::kEngineClockId;
        double simTime = 0.0;
        double dist = 0.0;
        double c = 343.0;
        if (!a.empty() && ev::isObject(a[0])) {
            ev::Persistent opts(a[0]);
            Value vClock = ev::getProperty(opts.get(), "clock");
            if (!ev::isUndefined(vClock)) clockId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(vClock)));
            Value vSim = ev::getProperty(opts.get(), "simTime");
            if (!ev::isUndefined(vSim)) simTime = ev::toDouble(vSim);
            Value vDist = ev::getProperty(opts.get(), "distance");
            if (!ev::isUndefined(vDist)) dist = ev::toDouble(vDist);
            Value vC = ev::getProperty(opts.get(), "speedOfSound");
            if (!ev::isUndefined(vC)) c = ev::toDouble(vC);
        }
        auto* ae = eng->audioEngine();
        const auto s = eng->audioTimeline().scheduleForSimTime(ae, clockId, simTime, dist, c);
        const int sr = ae ? ae->sampleRate() : 48000;
        ObjectBuilder o;
        o.set("emitSample", ev::fromDouble(static_cast<double>(s.emitSample)));
        o.set("idealEmitSample", ev::fromDouble(static_cast<double>(s.idealEmitSample)));
        o.set("emitTime", ev::fromDouble(static_cast<double>(s.emitSample) / static_cast<double>(sr)));
        o.set("predictedDisplayMs", ev::fromDouble(s.predictedDisplayMs));
        o.set("lateMs", ev::fromDouble(s.lateMs));
        o.set("hardwareFloorMs", ev::fromDouble(s.hardwareFloorMs));
        o.set("pipelineLateMs", ev::fromDouble(s.pipelineLateMs));
        o.set("eventId", ev::fromDouble(static_cast<double>(s.traceEventId)));
        return o.get();
    });

    audioObj.def("syncTrace", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = requireEngine();
        if (!eng) return ev::makeArray(0);
        size_t maxN = 256;
        if (!a.empty() && ev::isNumber(a[0])) {
            maxN = static_cast<size_t>(std::clamp(ev::toDouble(a[0]), 0.0, 1024.0));
        }
        const auto entries = eng->audioTimeline().recentTrace(maxN);
        ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(entries.size())));
        for (uint32_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            ObjectBuilder o;
            o.set("eventId", ev::fromDouble(static_cast<double>(e.eventId)));
            o.set("clockId", ev::fromDouble(static_cast<double>(e.clockId)));
            o.set("targetFrame", ev::fromDouble(static_cast<double>(e.targetFrame)));
            o.set("simTime", ev::fromDouble(e.simTimeSec));
            o.set("predictedDisplayMs", ev::fromDouble(e.predictedDisplayMs));
            o.set("actualDisplayMs", ev::fromDouble(e.actualDisplayMs));
            o.set("distanceM", ev::fromDouble(e.distanceM));
            o.set("propagationDelayMs", ev::fromDouble(e.propagationDelayMs));
            o.set("idealEmitSample", ev::fromDouble(static_cast<double>(e.idealEmitSample)));
            o.set("actualEmitSample", ev::fromDouble(static_cast<double>(e.actualEmitSample)));
            o.set("earOffsetMs", ev::fromDouble(e.earOffsetMs));
            o.set("hardwareFloorMs", ev::fromDouble(e.hardwareFloorMs));
            o.set("lateMs", ev::fromDouble(e.lateMs));
            o.set("pipelineLateMs", ev::fromDouble(e.pipelineLateMs));
            arr.set(ev::setElement(arr.get(), i, o.get()));
        }
        return arr.get();
    });

    audioObj.def("clearSyncTrace", 0, [](Value, std::span<const Value>) -> Value {
        if (auto* eng = requireEngine()) eng->audioTimeline().clearTrace();
        return ev::undefined();
    });

    audioObj.def("timelineStats", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = requireEngine();
        ObjectBuilder o;
        if (eng) {
            const auto s = eng->audioTimeline().stats();
            o.set("totalScheduled", ev::fromDouble(static_cast<double>(s.totalScheduled)));
            o.set("lateEvents", ev::fromDouble(static_cast<double>(s.lateEvents)));
            o.set("pipelineLateEvents", ev::fromDouble(static_cast<double>(s.pipelineLateEvents)));
            o.set("lastDisplayLeadMs", ev::fromDouble(s.lastDisplayLeadMs));
            o.set("lastTotalAudioLatencyMs", ev::fromDouble(s.lastTotalAudioLatencyMs));
            o.set("injectedGpuLatencyMs", ev::fromDouble(s.injectedGpuLatencyMs));
            o.set("lateHist", makeHistogramValue(s.lateHist));
            o.set("pipelineLateHist", makeHistogramValue(s.pipelineLateHist));
        }
        return o.get();
    });

    installWorldAudioEmittersApi(audioObj);
    installWorldAudioGpuApi(audioObj);
    installWorldAudioAcousticsApi(audioObj);
    installAudioOutputApi(audioObj);
    installAudioInputApi(audioObj);
    installAudioCaptionsApi(audioObj);

    broObj.set(ev::setProperty(broObj.get(), "audio", audioObj.get()));
    installAudioCaptionsProps(audioObj.get());
}

} // namespace bro::bronze_host
