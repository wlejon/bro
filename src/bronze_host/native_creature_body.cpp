// native_creature_body.cpp — a Creature with weight: `creature.makeBody(world, opts)` builds its body in a bro.dynamics
// world (scene/creature/creature_body.h); `move(dt)` before the world's step, `follow()` after it; `body` reports.

#include "bronze_host/host_rooted.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_creature.h"
#include "bronze_host/native_dynamics_internal.h"
#include "dynamics/world.h"
#include "scene/creature/creature_body.h"
#include "scene/creature/creature_rig.h"

namespace bro::bronze_host {

namespace cr = scene::creature;
using dynamics_detail::g_dynamicsWorldClass;
using dynamics_detail::HostDynamicsWorld;
using dynamics_detail::worldOf;

HostCreatureCell::~HostCreatureCell() {
    if (body && bodyWorld >= 0)
        if (auto* w = worldOf(bodyWorld)) { w->join(); body->remove(*w); }
}

namespace {

HostCreatureCell* bodyCellOf(Value self) {
    auto* c = static_cast<HostCreatureCell*>(g_creatureClass.unwrap(self));
    return (c && c->tag == kHostCreatureTag) ? c : nullptr;
}

float numberOr(Value o, const char* k, float dflt) {
    Value v = ev::getProperty(o, k);
    return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : dflt;
}

}  // namespace

Value creatureMakeBody(Value self, std::span<const Value> a) {
    auto* c = bodyCellOf(self);
    auto* rig = c ? c->rig() : nullptr;
    if (!rig) return ev::throwTypeError("makeBody: the creature is gone");
    if (a.empty()) return ev::throwTypeError("makeBody(world, opts): a bro.dynamics world is required");
    auto* hw = static_cast<HostDynamicsWorld*>(g_dynamicsWorldClass.unwrap(a[0]));
    auto* w = hw ? worldOf(hw->worldId) : nullptr;
    if (!w) return ev::throwTypeError("makeBody(world, opts): a bro.dynamics world is required");
    if (a.size() < 2 || !ev::isObject(a[1])) return ev::throwTypeError("makeBody(world, opts): opts.parts (its flesh) is required");
    const Rooted opts(a[1]);
    std::vector<cr::FleshPart> parts;
    std::string err;
    if (!readFleshParts(ev::getProperty(opts, "parts"), parts, &err)) return ev::throwTypeError("makeBody: " + err);
    cr::BodyOptions o;
    o.mass = numberOr(opts, "mass", o.mass);
    o.hold = numberOr(opts, "hold", o.hold);
    o.stiffness = numberOr(opts, "stiffness", o.stiffness);
    o.stepGain = numberOr(opts, "stepGain", o.stepGain);
    o.friction = numberOr(opts, "friction", o.friction);
    o.layers = static_cast<std::uint32_t>(numberOr(opts, "layers", static_cast<float>(o.layers)));
    o.mask = static_cast<std::uint32_t>(numberOr(opts, "mask", static_cast<float>(o.mask)));
    if (!(o.mass > 0.0f)) return ev::throwRangeError("makeBody: mass must be over 0");
    // (Its motor blocks' options, if any are given.)
    {
        const Rooted m(ev::getProperty(opts, "motor"));
        if (ev::isObject(m)) {
            o.legStiffness = numberOr(m, "legStiffness", o.legStiffness);
            o.legDamping = numberOr(m, "legDamping", o.legDamping);
            o.pad = std::max(0.0f, static_cast<float>(numberOr(m, "pad", o.pad)));
            o.swingHz = std::max(0.0f, static_cast<float>(numberOr(m, "swingHz", o.swingHz)));
            o.swingMost = std::max(0.0f, static_cast<float>(numberOr(m, "swingMost", o.swingMost)));
            o.follow = std::max(0.0f, static_cast<float>(numberOr(m, "follow", o.follow)));
            o.stance = std::max(0.0f, static_cast<float>(numberOr(m, "stance", o.stance)));
            o.runStiffness = std::max(0.0f, static_cast<float>(numberOr(m, "runStiffness", o.runStiffness)));
            o.runSwingMost = std::max(0.0f, static_cast<float>(numberOr(m, "runSwingMost", o.runSwingMost)));
            o.righting = std::max(0.0f, static_cast<float>(numberOr(m, "righting", o.righting)));
            o.stanceHip = std::clamp(static_cast<float>(numberOr(m, "stanceHip", o.stanceHip)), 0.0f, 1.0f);
            o.steadyHead = std::clamp(static_cast<float>(numberOr(m, "steadyHead", o.steadyHead)), 0.0f, 1.0f);
            o.hand = std::max(0.0f, static_cast<float>(numberOr(m, "hand", o.hand)));
            o.pace = std::max(0.0f, static_cast<float>(numberOr(m, "pace", o.pace)));
            o.wave = std::max(0.0f, static_cast<float>(numberOr(m, "wave", o.wave)));
            o.waves = std::max(0.1f, static_cast<float>(numberOr(m, "waves", o.waves)));
            o.scales = std::max(0.0f, static_cast<float>(numberOr(m, "scales", o.scales)));
            o.getUp = std::max(0.0f, static_cast<float>(numberOr(m, "getUp", o.getUp)));
        }
    }
    // (Riders: bone names or indices.)
    const Rooted ride(ev::getProperty(opts, "ride"));
    if (ev::isObject(ride)) {
        Value lenV = ev::getProperty(ride, "length");
        const uint32_t n = ev::isNumber(lenV) ? static_cast<uint32_t>(ev::toDouble(lenV)) : 0;
        const auto& bones = rig->def().bones;
        for (uint32_t i = 0; i < n && i < bones.size(); ++i) {
            Value e = ev::getElement(ride, i);
            int b = -1;
            if (ev::isNumber(e)) b = static_cast<int>(ev::toDouble(e));
            else if (ev::isString(e)) {
                const std::string name = ev::toUtf8(e);
                for (size_t k = 0; k < bones.size(); ++k) if (bones[k].name == name) b = static_cast<int>(k);
            }
            if (b < 0 || b >= static_cast<int>(bones.size())) return ev::throwRangeError("makeBody: ride names a bone it has not");
            o.ride.push_back(b);
        }
    }
    w->join();
    if (c->body && c->bodyWorld >= 0)
        if (auto* old = worldOf(c->bodyWorld)) { old->join(); c->body->remove(*old); }
    c->body = std::make_unique<cr::CreatureBody>(*rig, *w, parts, std::move(o));
    c->bodyWorld = hw->worldId;
    return self;
}

Value creatureMove(Value self, std::span<const Value> a) {
    auto* c = bodyCellOf(self);
    auto* rig = c ? c->rig() : nullptr;
    auto* w = c && c->body ? worldOf(c->bodyWorld) : nullptr;
    if (!rig || !w) return ev::throwTypeError("move(dt): the creature has no body (makeBody first), or its world is gone");
    const float dt = !a.empty() && ev::isNumber(a[0]) ? static_cast<float>(ev::toDouble(a[0])) : 0.0f;
    w->join();
    c->body->drive(*rig, *w, dt);
    return self;
}

Value creatureFollow(Value self, std::span<const Value>) {
    auto* c = bodyCellOf(self);
    auto* rig = c ? c->rig() : nullptr;
    auto* w = c && c->body ? worldOf(c->bodyWorld) : nullptr;
    if (!rig || !w) return ev::throwTypeError("follow(): the creature has no body (makeBody first), or its world is gone");
    w->join();
    c->body->follow(*rig, *w);
    return self;
}

Value creatureBodyInfo(Value self, std::span<const Value>) {
    auto* c = bodyCellOf(self);
    if (!c || !c->body) return ev::null();
    const auto& bodies = c->body->bodies();
    ev::ArrayBuilder ids;
    for (auto b : bodies) ids.push(b == dynamics::kWorld ? ev::fromDouble(-1) : ev::fromDouble(static_cast<double>(b)));
    ev::ObjectBuilder ob;
    ob.set("bodies", ids.get());
    ob.set("mass", ev::fromDouble(c->body->mass()));
    ob.set("assist", ev::fromDouble(c->body->assistNow()));
    ob.set("assistMean", ev::fromDouble(c->body->assistMean()));
    const auto te = c->body->trunkError();
    ev::ArrayBuilder err;
    err.push(ev::fromDouble(te.x)); err.push(ev::fromDouble(te.y)); err.push(ev::fromDouble(te.z));
    ob.set("trunkError", err.get());
    auto vec3 = [](bromath::Vec3 v) {
        ev::ArrayBuilder b;
        b.push(ev::fromDouble(v.x)); b.push(ev::fromDouble(v.y)); b.push(ev::fromDouble(v.z));
        return b.get();
    };
    ob.set("fallen", ev::fromBool(c->body->fallen()));
    ob.set("askedForce", vec3(c->body->askedForce()));
    ob.set("askedMoment", vec3(c->body->askedMoment()));
    ob.set("groundForce", vec3(c->body->groundForce()));
    ob.set("groundMoment", vec3(c->body->groundMoment()));
    ob.set("pushMost", ev::fromDouble(c->body->pushMost()));
    ob.set("stumbles", ev::fromDouble(c->body->stumbles()));
    ob.set("falls", ev::fromDouble(c->body->falls()));
    ob.set("getUps", ev::fromDouble(c->body->getUps()));
    ob.set("recovering", ev::fromDouble(c->body->recovering()));
    ob.set("getUp", ev::fromDouble(c->body->getUpNow()));
    ob.set("pace", ev::fromDouble(c->body->pace()));
    ob.set("paceAdded", ev::fromDouble(c->body->paceAdded()));
    ob.set("height", ev::fromDouble(c->body->height()));
    ev::ArrayBuilder lf, ls;
    for (float v : c->body->legForce()) lf.push(ev::fromDouble(v));
    for (float v : c->body->legStretch()) ls.push(ev::fromDouble(v));
    ob.set("legForce", lf.get());
    ob.set("legStretch", ls.get());
    ob.set("righting", ev::fromDouble(c->body->rightingNow()));
    ob.set("rightingMean", ev::fromDouble(c->body->rightingMean()));
    return ob.get();
}

}  // namespace bro::bronze_host
