// Gradient-based procedural creature gait optimization (`creature.optimizeGait(opts?)`):
// Optimizes a live `CreatureRig`'s `GaitDef` continuous parameters (`duty`, `lift`,
// `strideA`, `strideB`, `bob`, `fold`) via projected Adam over simulated `CreatureRig`
// rollouts to minimize foot over-extension (`stretch`), hip slide (`slid`), excessive
// heel roll (`roll`), forced out-of-turn steps, torso dip (`dipped`), and pitch gyration.

#include "bronze_host/native_creature.h"
#include "scene/creature/creature_rig.h"
#include "scene/nodes/skinned_mesh_node.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace cr = scene::creature;

namespace {

struct GaitMetrics {
    double cost = 0.0;
    double meanStretch = 0.0;
    double meanSlide = 0.0;
    double meanDip = 0.0;
    double meanPitch = 0.0;
    double forcedFrac = 0.0;
};

struct GaitParamBounds {
    double lo, hi, scale;
};

constexpr std::array<GaitParamBounds, 6> kGaitBounds = {{
    {0.25, 0.85, 0.15}, // 0: duty
    {0.02, 0.35, 0.08}, // 1: lift
    {0.15, 2.50, 0.35}, // 2: stride[0]
    {0.02, 1.00, 0.15}, // 3: stride[1]
    {0.00, 0.18, 0.05}, // 4: bob
    {0.10, 2.00, 0.30}, // 5: fold
}};

GaitMetrics evalGaitRollout(scene::SkinnedMeshNode& node, const cr::CreatureDef& baseDef,
                            const cr::GroundRef& ground, int gaitIdx,
                            const std::array<double, 6>& p,
                            float targetSpeed, int simSteps, float dt) {
    cr::CreatureDef def = baseDef;
    auto& g = def.gaits[static_cast<size_t>(gaitIdx)];
    g.duty = static_cast<float>(p[0]);
    g.lift = static_cast<float>(p[1]);
    g.stride[0] = static_cast<float>(p[2]);
    g.stride[1] = static_cast<float>(p[3]);
    g.bob = static_cast<float>(p[4]);
    g.fold = static_cast<float>(p[5]);

    cr::CreatureRig trial(node, std::move(def));
    if (ground) trial.setGround(ground);
    trial.place(0.0f, 0.0f, 0.0f);
    trial.going = targetSpeed;

    // Warm up 15 steps to enter steady-state locomotion
    for (int i = 0; i < 15; ++i) trial.step(dt);

    GaitMetrics m;
    const int nLegs = std::max(1, static_cast<int>(trial.feet().size()));
    for (int i = 0; i < simSteps; ++i) {
        trial.step(dt);
        double stepStretch = 0.0, stepSlide = 0.0, stepRoll = 0.0, stepForced = 0.0;
        for (const auto& f : trial.feet()) {
            stepStretch += static_cast<double>(f.stretch);
            stepSlide += static_cast<double>(f.slid);
            const double excessRoll = std::max(0.0, static_cast<double>(f.roll) - 0.35);
            stepRoll += excessRoll;
            if (f.forced) stepForced += 1.0;
        }
        stepStretch /= nLegs;
        stepSlide /= nLegs;
        stepRoll /= nLegs;
        stepForced /= nLegs;

        const double dip = std::fabs(static_cast<double>(trial.dipped()));
        const double pitch = std::fabs(static_cast<double>(trial.gaitPitch()));
        m.meanStretch += stepStretch;
        m.meanSlide += stepSlide;
        m.meanDip += dip;
        m.meanPitch += pitch;
        m.forcedFrac += stepForced;

        // Smooth physical gait quality objective (strain + slip + dip + pitch + forced steps + excess bob)
        m.cost += 35.0 * stepStretch * stepStretch + 8.0 * stepStretch
                + 15.0 * stepSlide * stepSlide
                + 6.0 * stepRoll * stepRoll
                + 20.0 * dip * dip + 3.0 * dip
                + 4.0 * pitch * pitch
                + 1.5 * stepForced
                + 6.0 * p[4] * p[4];
    }
    const double inv = 1.0 / static_cast<double>(std::max(1, simSteps));
    m.cost *= inv;
    m.meanStretch *= inv;
    m.meanSlide *= inv;
    m.meanDip *= inv;
    m.meanPitch *= inv;
    m.forcedFrac *= inv;
    return m;
}

Value buildMetricsJs(const GaitMetrics& m) {
    ev::ObjectBuilder o;
    o.set("cost", ev::fromDouble(m.cost));
    o.set("meanStretch", ev::fromDouble(m.meanStretch));
    o.set("meanSlide", ev::fromDouble(m.meanSlide));
    o.set("meanDip", ev::fromDouble(m.meanDip));
    o.set("meanPitch", ev::fromDouble(m.meanPitch));
    o.set("forcedFrac", ev::fromDouble(m.forcedFrac));
    return o.get();
}

Value buildParamsJs(const std::array<double, 6>& p) {
    ev::ObjectBuilder o;
    o.set("duty", ev::fromDouble(p[0]));
    o.set("lift", ev::fromDouble(p[1]));
    o.set("strideA", ev::fromDouble(p[2]));
    o.set("strideB", ev::fromDouble(p[3]));
    o.set("bob", ev::fromDouble(p[4]));
    o.set("fold", ev::fromDouble(p[5]));
    return o.get();
}

}  // namespace

Value creatureOptimizeGait(Value self, std::span<const Value> args) {
    auto* cell = static_cast<HostCreatureCell*>(g_creatureClass.unwrap(self));
    if (!cell || cell->tag != kHostCreatureTag) {
        return ev::throwTypeError("Creature.optimizeGait: invalid receiver");
    }
    auto* node = cell->node();
    auto* rig = cell->rig();
    if (!node || !rig) return ev::throwError("Creature.optimizeGait: creature node destroyed");
    if (rig->def().gaits.empty()) return ev::throwRangeError("Creature.optimizeGait: creature has no gaits");

    int gaitIdx = 0;
    float targetSpeed = -1.0f;
    int steps = 30;
    int simSteps = 45;
    float dt = 1.0f / 30.0f;
    double lr = 0.08;
    bool applyLive = true;

    if (!args.empty() && ev::isObject(args[0])) {
        ev::Persistent o(args[0]);
        auto rn = [&](const char* k, double& dst) {
            Value v = ev::getProperty(o.get(), k);
            if (ev::isNumber(v)) dst = ev::toDouble(v);
        };
        double gi = 0, ts = -1.0, st = steps, ss = simSteps, dtd = dt;
        rn("gaitIndex", gi); gaitIdx = std::clamp(static_cast<int>(gi), 0, static_cast<int>(rig->def().gaits.size()) - 1);
        rn("targetSpeed", ts); targetSpeed = static_cast<float>(ts);
        rn("steps", st); steps = std::clamp(static_cast<int>(st), 1, 300);
        rn("simSteps", ss); simSteps = std::clamp(static_cast<int>(ss), 10, 300);
        rn("dt", dtd); dt = static_cast<float>(std::max(1e-3, dtd));
        rn("lr", lr);
        Value ap = ev::getProperty(o.get(), "apply");
        if (ev::isBool(ap)) applyLive = ev::toBool(ap);
    }

    const cr::CreatureDef baseDef = rig->def();
    const auto& g0 = baseDef.gaits[static_cast<size_t>(gaitIdx)];
    if (!(targetSpeed > 0.0f)) targetSpeed = std::max(0.6f, g0.speed > 0.0f ? g0.speed : 1.5f);

    // The gait as given is what it is measured against and what is kept unless something beats it;
    // the search itself starts from it brought inside the bounds.
    const std::array<double, 6> initP = {
        static_cast<double>(g0.duty), static_cast<double>(g0.lift), static_cast<double>(g0.stride[0]),
        static_cast<double>(g0.stride[1]), static_cast<double>(g0.bob), static_cast<double>(g0.fold),
    };
    std::array<double, 6> p = initP;
    for (int j = 0; j < 6; ++j) p[j] = std::clamp(p[j], kGaitBounds[j].lo, kGaitBounds[j].hi);
    std::array<double, 6> bestP = initP;

    const GaitMetrics beforeM = evalGaitRollout(*node, baseDef, rig->ground(), gaitIdx, initP, targetSpeed, simSteps, dt);
    GaitMetrics bestM = beforeM;
    bool improved = false;

    std::array<double, 6> mBuf{}, vBuf{};
    const double beta1 = 0.9, beta2 = 0.999, eps = 1e-8;

    for (int it = 1; it <= steps; ++it) {
        std::array<double, 6> grad{};
        for (int j = 0; j < 6; ++j) {
            const double h = 0.04 * kGaitBounds[j].scale;
            const double saved = p[j];
            const double vp = std::clamp(saved + h, kGaitBounds[j].lo, kGaitBounds[j].hi);
            const double vm = std::clamp(saved - h, kGaitBounds[j].lo, kGaitBounds[j].hi);
            const double denom = vp - vm;
            if (denom > 1e-8) {
                p[j] = vp;
                const double cp = evalGaitRollout(*node, baseDef, rig->ground(), gaitIdx, p, targetSpeed, simSteps, dt).cost;
                p[j] = vm;
                const double cm = evalGaitRollout(*node, baseDef, rig->ground(), gaitIdx, p, targetSpeed, simSteps, dt).cost;
                p[j] = saved;
                grad[j] = (cp - cm) / denom;
            }
        }
        const double bc1 = 1.0 - std::pow(beta1, static_cast<double>(it));
        const double bc2 = 1.0 - std::pow(beta2, static_cast<double>(it));
        for (int j = 0; j < 6; ++j) {
            mBuf[j] = beta1 * mBuf[j] + (1.0 - beta1) * grad[j];
            vBuf[j] = beta2 * vBuf[j] + (1.0 - beta2) * grad[j] * grad[j];
            const double delta = (lr * kGaitBounds[j].scale) * (mBuf[j] / bc1) / (std::sqrt(vBuf[j] / bc2) + eps);
            p[j] = std::clamp(p[j] - delta, kGaitBounds[j].lo, kGaitBounds[j].hi);
        }
        const GaitMetrics curM = evalGaitRollout(*node, baseDef, rig->ground(), gaitIdx, p, targetSpeed, simSteps, dt);
        if (curM.cost < bestM.cost) {
            bestM = curM;
            bestP = p;
            improved = true;
        }
    }

    const bool applied = applyLive && improved;
    if (applied) {
        auto& gLive = rig->defMut().gaits[static_cast<size_t>(gaitIdx)];
        gLive.duty = static_cast<float>(bestP[0]);
        gLive.lift = static_cast<float>(bestP[1]);
        gLive.stride[0] = static_cast<float>(bestP[2]);
        gLive.stride[1] = static_cast<float>(bestP[3]);
        gLive.bob = static_cast<float>(bestP[4]);
        gLive.fold = static_cast<float>(bestP[5]);
    }
    // Re-pose the live node from the actual live rig so trial steps never corrupt its rendered palette
    rig->step(0.0f);

    ev::Persistent initJs(buildParamsJs(initP));
    ev::Persistent finalJs(buildParamsJs(bestP));
    ev::Persistent beforeJs(buildMetricsJs(beforeM));
    ev::Persistent afterJs(buildMetricsJs(bestM));

    ev::ObjectBuilder out;
    out.set("gaitIndex", ev::fromDouble(gaitIdx));
    out.set("steps", ev::fromDouble(steps));
    out.set("applied", ev::fromBool(applied));
    out.set("initialCost", ev::fromDouble(beforeM.cost));
    out.set("finalCost", ev::fromDouble(bestM.cost));
    out.set("initialParams", initJs.get());
    out.set("params", finalJs.get());
    out.set("metricsBefore", beforeJs.get());
    out.set("metricsAfter", afterJs.get());
    return out.get();
}

}  // namespace bro::bronze_host
