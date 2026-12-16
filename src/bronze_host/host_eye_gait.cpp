// `bro.eye.gait(creature, opts?)`: how well a creature's rig keeps its feet
// (eye/eye_gait.h), over steps the caller takes or the rig's own.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_eye_creative.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/native_creature.h"
#include "eye/eye_gait.h"
#include "scene/creature/creature_rig.h"

#include <algorithm>
#include <cmath>

namespace bro::bronze_host::eye_detail {

namespace {

float numOr(Value opts, const char* key, float dflt) {
    Value v = ev::getProperty(opts, key);
    if (!ev::isNumber(v)) return dflt;
    const double d = ev::toDouble(v);
    return std::isfinite(d) ? static_cast<float>(d) : dflt;
}

Value xyz(const float at[3]) {
    ev::ArrayBuilder ab;
    for (int k = 0; k < 3; ++k) ab.push(ev::fromDouble(at[k]));
    return ab.build();
}

}  // namespace

Value jsEyeGait(Value, std::span<const Value> a) {
    auto* cell = a.empty() ? nullptr : static_cast<HostCreatureCell*>(g_creatureClass.unwrap(a[0]));
    if (!cell || cell->tag != kHostCreatureTag || !cell->rig())
        return ev::throwTypeError("bro.eye.gait(creature, opts?) requires a live Creature");

    eye::GaitOptions go;
    int steps = 240;
    float dt = 1.0f / 60.0f;
    ev::Persistent stepFn;
    bool hasStep = false;
    if (a.size() >= 2 && ev::isObject(a[1])) {
        const Rooted opts(a[1]);
        steps = std::clamp(static_cast<int>(numOr(opts, "steps", 240.0f)), 3, 100000);
        dt = std::clamp(numOr(opts, "dt", dt), 1e-4f, 0.25f);
        go.slipTol = std::max(0.0f, numOr(opts, "slipTol", go.slipTol));
        go.sinkTol = std::max(0.0f, numOr(opts, "sinkTol", go.sinkTol));
        go.floatTol = std::max(0.0f, numOr(opts, "floatTol", go.floatTol));
        go.popTol = std::max(1e-5f, numOr(opts, "popTol", go.popTol));
        if (Value sf = ev::getProperty(opts, "step"); ev::isFunction(sf)) {
            stepFn.set(sf);
            hasStep = true;
        }
    }

    eye::GaitWatch watch(go);
    for (int k = 0; k < steps; ++k) {
        if (hasStep) {
            Value args[2] = {ev::fromDouble(k), ev::fromDouble(dt)};
            (void)ev::call(stepFn.get(), ev::undefined(), args);
        } else if (auto* rig = cell->rig()) {
            rig->step(dt);
        }
        auto* rig = cell->rig();
        if (!rig) return ev::throwError("bro.eye.gait: the creature went away while it was watched");
        watch.sample(*rig);
    }

    const eye::GaitReport r = watch.report();
    const auto& def = cell->rig()->def();
    ObjectBuilder o;
    o.set("ok", ev::fromBool(r.ok));
    o.set("steps", ev::fromDouble(r.steps));
    ev::ArrayBuilder legs;
    for (const eye::GaitLeg& g : r.legs) {
        ObjectBuilder l;
        l.set("leg", ev::fromDouble(g.leg));
        l.set("stances", ev::fromDouble(g.stances));
        l.set("slipMax", ev::fromDouble(g.slipMax));
        l.set("slipMean", ev::fromDouble(g.slipMean));
        l.set("sinkMax", ev::fromDouble(g.sinkMax));
        l.set("floatMax", ev::fromDouble(g.floatMax));
        l.set("scuffMin", ev::fromDouble(g.scuffMin));
        l.set("stretchedFrac", ev::fromDouble(g.stretchedFrac));
        legs.push(l.build());
    }
    o.set("legs", legs.build());
    o.set("popCount", ev::fromDouble(r.popCount));
    o.set("worstPop", ev::fromDouble(r.worstPop));
    o.set("worstBone", r.worstBone >= 0 && r.worstBone < static_cast<int>(def.bones.size())
                           ? ev::fromUtf8(def.bones[r.worstBone].name) : ev::null());
    ev::ArrayBuilder issues;
    for (const eye::GaitIssue& i : r.issues) {
        ObjectBuilder b;
        b.set("kind", ev::fromUtf8(i.kind));
        if (i.leg >= 0) b.set("leg", ev::fromDouble(i.leg));
        if (i.bone >= 0 && i.bone < static_cast<int>(def.bones.size())) b.set("bone", ev::fromUtf8(def.bones[i.bone].name));
        b.set("step", ev::fromDouble(i.step));
        b.set("value", ev::fromDouble(i.value));
        b.set("at", xyz(i.at));
        issues.push(b.build());
    }
    o.set("issues", issues.build());
    return o.build();
}

}  // namespace bro::bronze_host::eye_detail
