// native_creature.cpp — bro.creature: `scene.createCreature` (a skinned mesh
// posed by a CreatureRig), the Creature handle that drives it, the Ground it
// walks on, and `flesh()` (a body from tapered parts, skinned).

#include "bronze_host/native_creature.h"

#include "bronze_host/host_rooted.h"
#include "bronze_host/host_values.h"
#include "scene/creature/creature_rig.h"
#include "scene/creature/flesh.h"
#include "scene/nodes/skinned_mesh_node.h"

#include <cmath>

namespace bro::bronze_host {

namespace cr = scene::creature;

Value createSkinnedMeshValue(Value self, std::span<const Value> args);

scene::SkinnedMeshNode* HostCreatureCell::node() const {
    auto* g = graph();
    auto* n = g ? g->findById(nodeId) : nullptr;
    if (!n || n->type() != scene::SceneNode::Type::Mesh) return nullptr;
    return static_cast<scene::MeshNode*>(n)->asSkinnedMesh();
}

cr::CreatureRig* HostCreatureCell::rig() const {
    auto* n = node();
    return n ? n->creature() : nullptr;
}

namespace {

HostCreatureCell* cellOf(Value self) {
    auto* c = static_cast<HostCreatureCell*>(g_creatureClass.unwrap(self));
    return (c && c->tag == kHostCreatureTag) ? c : nullptr;
}

cr::CreatureRig* rigOf(Value self) {
    auto* c = cellOf(self);
    return c ? c->rig() : nullptr;
}

HostGroundCell* groundOf(Value v) {
    if (!ev::isObject(v)) return nullptr;
    auto* c = static_cast<HostGroundCell*>(g_groundClass.unwrap(v));
    return (c && c->tag == kHostGroundTag) ? c : nullptr;
}

float argF(std::span<const Value> a, size_t i, float dflt = 0.0f) {
    if (i >= a.size() || !ev::isNumber(a[i])) return dflt;
    const double d = ev::toDouble(a[i]);
    return std::isfinite(d) ? static_cast<float>(d) : dflt;
}

Value vec3Value(cr::Vec3 v) {
    ev::ArrayBuilder ab;
    ab.push(ev::fromDouble(v.x));
    ab.push(ev::fromDouble(v.y));
    ab.push(ev::fromDouble(v.z));
    return ab.get();
}

using Getter = float (*)(const cr::CreatureRig&);
using Setter = void (*)(cr::CreatureRig&, float);

// The accessor bound as a function argument, not a template one: GCC 12
// cannot take a lambda as a non-type template argument (an unresolved
// overload there), and rawProp holds a NativeFn anyway.
ev::NativeFn getF(Getter g) {
    return [g](Value self, std::span<const Value>) -> Value {
        auto* r = rigOf(self);
        return ev::fromDouble(r ? g(*r) : 0.0);
    };
}

ev::NativeFn setF(Setter set) {
    return [set](Value self, std::span<const Value> a) -> Value {
        if (auto* r = rigOf(self); r && !a.empty() && ev::isNumber(a[0])) {
            const double d = ev::toDouble(a[0]);
            if (std::isfinite(d)) set(*r, static_cast<float>(d));
        }
        return ev::undefined();
    };
}

Value creatureStep(Value self, std::span<const Value> a) {
    auto* c = cellOf(self);
    auto* r = c ? c->rig() : nullptr;
    if (!r) return self;
    auto* g = c->graph();
    const cr::Vec3 eye = g ? g->cameraEye() : cr::Vec3{0, 0, 0};
    r->step(std::max(0.0f, argF(a, 0)), g ? &eye : nullptr, std::max(0.0f, argF(a, 1)));
    return self;
}

Value creatureFeet(Value self, std::span<const Value>) {
    auto* r = rigOf(self);
    if (!r) return makeEmptyArray();
    const auto& feet = r->feet();
    return hostArrayOf(feet.size(), [&](size_t i) {
        const auto& f = feet[i];
        ev::ObjectBuilder ob;
        ob.set("at", vec3Value(f.at));
        ob.set("to", vec3Value(f.to));
        ob.set("lifted", ev::fromBool(f.lifted));
        ob.set("lift", ev::fromDouble(f.lift));
        ob.set("grounded", ev::fromDouble(f.grounded));
        ob.set("stretch", ev::fromDouble(f.stretch));
        ob.set("roll", ev::fromDouble(f.roll));
        return ob.get();
    });
}

Value creatureFootfalls(Value self, std::span<const Value>) {
    auto* r = rigOf(self);
    if (!r) return makeEmptyArray();
    const auto falls = r->takeFootfalls();
    return hostArrayOf(falls.size(), [&](size_t i) {
        const auto& f = falls[i];
        ev::ObjectBuilder ob;
        ob.set("leg", ev::fromDouble(f.leg));
        ob.set("kind", ev::fromUtf8(f.kind ? "down" : "lift"));
        ob.set("at", vec3Value(f.at));
        ob.set("speed", ev::fromDouble(f.speed));
        ob.set("hit", ev::fromDouble(f.hit));
        return ob.get();
    });
}

Value creatureBoneWorld(Value self, std::span<const Value> a) {
    auto* r = rigOf(self);
    if (!r || a.empty()) return ev::null();
    int b = -1;
    if (ev::isString(a[0])) b = cr::findBone(r->def(), ev::toUtf8(a[0]));
    else if (ev::isNumber(a[0])) b = static_cast<int>(ev::toDouble(a[0]));
    float m[16];
    if (!r->boneWorld(b, m)) return ev::null();
    return makeFloat32Array(m, 16);
}

Value creatureSetGround(Value self, std::span<const Value> a) {
    auto* c = cellOf(self);
    auto* r = c ? c->rig() : nullptr;
    if (!r) return self;
    auto* gc = a.empty() ? nullptr : groundOf(a[0]);
    r->setGround(gc ? gc->patches : nullptr);
    c->groundValue.set(gc ? a[0] : ev::undefined());
    return self;
}

Value groundSet(Value self, std::span<const Value> a) {
    auto* gc = groundOf(self);
    if (!gc) return ev::throwTypeError("Ground.set: invalid this");
    if (a.size() < 7 || !ev::isString(a[0])) return ev::throwTypeError("Ground.set(key, x0, z0, cell, cols, rows, heights)");
    std::vector<float> h;
    if (!readFloatVector(a[6], h)) return ev::throwTypeError("Ground.set: heights must be numbers");
    const int cols = static_cast<int>(argF(a, 4)), rows = static_cast<int>(argF(a, 5));
    if (!gc->patches->set(ev::toUtf8(a[0]), argF(a, 1), argF(a, 2), argF(a, 3), cols, rows, h.data(), h.size()))
        return ev::throwRangeError("Ground.set: need cols x rows heights (each 2 or more) and a cell over 0");
    return self;
}

Value groundHeightAt(Value self, std::span<const Value> a) {
    auto* gc = groundOf(self);
    float y = 0.0f;
    if (!gc || !gc->patches->heightAt(argF(a, 0), argF(a, 1), y)) return ev::null();
    return ev::fromDouble(y);
}

}  // namespace

bool readFleshParts(Value arrV, std::vector<cr::FleshPart>& parts, std::string* err) {
    if (!ev::isObject(arrV)) { *err = "parts must be a non-empty array"; return false; }
    const Rooted arr(arrV);
    Value lenV = ev::getProperty(arr, "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len) || len == 0) {
        *err = "parts must be a non-empty array";
        return false;
    }
    parts.clear();
    parts.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
        const Rooted p(ev::getElement(arr, i));
        cr::FleshPart part;
        std::vector<float> va, vb;
        if (!readFloatVector(ev::getProperty(p, "a"), va) || va.size() < 3 ||
            !readFloatVector(ev::getProperty(p, "b"), vb) || vb.size() < 3) {
            *err = "part " + std::to_string(i) + " needs a and b ([x, y, z])";
            return false;
        }
        part.a = {va[0], va[1], va[2]};
        part.b = {vb[0], vb[1], vb[2]};
        auto f = [&](const char* k, float& dst) { Value v = ev::getProperty(p, k); if (ev::isNumber(v)) dst = static_cast<float>(ev::toDouble(v)); };
        f("ra", part.ra);
        f("rb", part.rb);
        f("flat", part.flat);
        f("flatb", part.flatb);
        f("mid", part.mid);
        f("up", part.up);
        f("down", part.down);
        f("square", part.square);
        f("melt", part.melt);
        float run = 0.0f;
        f("run", run);
        part.run = static_cast<int>(run);
        part.cut = ev::toBool(ev::getProperty(p, "cut"));
        float bone = 0.0f;
        f("bone", bone);
        part.bone = static_cast<int>(bone);
        parts.push_back(part);
    }
    return true;
}

namespace {

Value fleshFn(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isObject(a[0])) return ev::throwTypeError("bro.creature.flesh(parts, opts?): parts is required");
    std::vector<cr::FleshPart> parts;
    std::string perr;
    if (!readFleshParts(a[0], parts, &perr)) return ev::throwTypeError("bro.creature.flesh: " + perr);
    cr::FleshOptions o;
    if (a.size() > 1 && ev::isObject(a[1])) {
        const Rooted opts(a[1]);
        auto f = [&](const char* k, float& dst) { Value v = ev::getProperty(opts, k); if (ev::isNumber(v)) dst = static_cast<float>(ev::toDouble(v)); };
        f("cell", o.cell);
        f("melt", o.melt);
        f("share", o.share);
        const Rooted parents(ev::getProperty(opts, "parents"));
        if (ev::isObject(parents)) {
            Value plen = ev::getProperty(parents, "length");
            uint32_t pn = 0;
            if (!ev::isNumber(plen) || !lengthWithin(ev::toDouble(plen), kMaxHostListLength, pn))
                return ev::throwTypeError("bro.creature.flesh: opts.parents must be an array of each bone's parent");
            o.parents.resize(pn);
            for (uint32_t i = 0; i < pn; ++i) {
                const Value p = ev::getElement(parents, i);
                const double d = ev::isNumber(p) ? ev::toDouble(p) : -1.0;
                // (A root, or anything that is not a bone's index, is -1.)
                o.parents[i] = (d >= 0.0 && d < static_cast<double>(pn)) ? static_cast<int>(d) : -1;
            }
        }
    }
    cr::FleshMesh m;
    if (!cr::buildFlesh(parts, o, m)) return ev::throwRangeError("bro.creature.flesh: the grid is too fine for the parts' extent, or an option is not over 0");
    ev::ObjectBuilder ob;
    ob.set("positions", makeFloat32Array(m.positions));
    ob.set("normals", makeFloat32Array(m.normals));
    ob.set("indices", makeUint32Array(m.indices.data(), m.indices.size()));
    ob.set("weights", makeFloat32Array(m.weights));
    ob.set("bones", makeUint32Array(m.bones.data(), m.bones.size()));
    return ob.get();
}

}  // namespace

Value createCreatureValue(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    if (!ev::isObject(opts)) return ev::throwTypeError("createCreature: an options object is required");
    requireSceneOptions(opts, "createCreature");
    cr::CreatureDef def;
    std::string err;
    if (!readCreatureDef(opts, def, &err)) return ev::throwTypeError("createCreature: " + err);
    const Rooted nodeVal(createSkinnedMeshValue(self, args));
    auto* sn = unwrapSceneNode(nodeVal);
    auto* node = (sn && sn->type() == scene::SceneNode::Type::Mesh) ? static_cast<scene::MeshNode*>(sn)->asSkinnedMesh() : nullptr;
    if (!node) return nodeVal.get();   // createSkinnedMesh threw
    if (!cr::CreatureRig::validate(def, node->boneCount(), &err)) {
        g->destroyNode(node);
        return ev::throwTypeError("createCreature: " + err);
    }
    auto rig = std::make_unique<cr::CreatureRig>(*node, std::move(def));
    auto cell = std::make_unique<HostCreatureCell>();
    cell->token = g->livenessToken();
    cell->nodeId = node->id();
    Value groundV = ev::getProperty(opts, "ground");
    if (auto* gc = groundOf(groundV)) {
        rig->setGround(gc->patches);
        cell->groundValue.set(groundV);
    }
    std::vector<float> at;
    float yaw = 0.0f;
    if (Value y = ev::getProperty(opts, "yaw"); ev::isNumber(y)) yaw = static_cast<float>(ev::toDouble(y));
    if (readFloatVector(ev::getProperty(opts, "at"), at) && at.size() >= 2) rig->place(at[0], at[1], yaw);
    else rig->place(node->position().x, node->position().z, yaw);
    if (Value st = ev::getProperty(opts, "step"); ev::isString(st)) node->setCreatureAutoStep(ev::toUtf8(st) != "manual");
    node->setCreature(std::move(rig));
    node->creature()->step(0.0f);
    const Rooted handle(g_creatureClass.createInstance(std::move(cell)));
    ev::setProperty(handle, "node", nodeVal.get());
    return handle.get();
}

void installCreatureApi(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "creature"));
    ev::Persistent creature(
        ev::bindClass<HostCreatureCell>(true)
            .rawCtor(0, [](Value, std::span<const Value>) -> Value {
                return ev::throwTypeError("bro.creature.Creature is not constructible: scene.createCreature makes one");
            })
            .rawProp("x", getF([](const cr::CreatureRig& r) { return r.x(); }))
            .rawProp("y", getF([](const cr::CreatureRig& r) { return r.y(); }))
            .rawProp("z", getF([](const cr::CreatureRig& r) { return r.z(); }))
            .rawProp("yaw", getF([](const cr::CreatureRig& r) { return r.yaw(); }))
            .rawProp("speed", getF([](const cr::CreatureRig& r) { return r.speed(); }))
            .rawProp("pitch", getF([](const cr::CreatureRig& r) { return r.pitch(); }))
            .rawProp("cycle", getF([](const cr::CreatureRig& r) { return r.cycle(); }))
            .rawProp("bob", getF([](const cr::CreatureRig& r) { return r.bob(); }))
            .rawProp("gaitPitch", getF([](const cr::CreatureRig& r) { return r.gaitPitch(); }))
            .rawProp("dipped", getF([](const cr::CreatureRig& r) { return r.dipped(); }))
            .rawProp("gait", getF([](const cr::CreatureRig& r) { return r.gaitLevel(); }))
            .rawProp("going", getF([](const cr::CreatureRig& r) { return r.going; }),
                     setF([](cr::CreatureRig& r, float v) { r.going = v; }))
            .rawProp("turn", getF([](const cr::CreatureRig& r) { return r.turn; }),
                     setF([](cr::CreatureRig& r, float v) { r.turn = v; }))
            .rawProp("lookYaw", getF([](const cr::CreatureRig& r) { return r.lookYaw; }),
                     setF([](cr::CreatureRig& r, float v) { r.lookYaw = v; }))
            .rawProp("lookPitch", getF([](const cr::CreatureRig& r) { return r.lookPitch; }),
                     setF([](cr::CreatureRig& r, float v) { r.lookPitch = v; }))
            .rawProp("tilt", getF([](const cr::CreatureRig& r) { return r.tilt; }),
                     setF([](cr::CreatureRig& r, float v) { r.tilt = v; }))
            .rawProp("roll", getF([](const cr::CreatureRig& r) { return r.roll; }),
                     setF([](cr::CreatureRig& r, float v) { r.roll = v; }))
            .rawProp("height", getF([](const cr::CreatureRig& r) { return r.height; }),
                     setF([](cr::CreatureRig& r, float v) { r.height = v; }))
            .rawProp("stepBias",
                     [](Value self, std::span<const Value>) -> Value {
                         auto* r = rigOf(self);
                         ev::ArrayBuilder ab;
                         ab.push(ev::fromDouble(r ? r->stepX : 0.0));
                         ab.push(ev::fromDouble(r ? r->stepZ : 0.0));
                         return ab.get();
                     },
                     [](Value self, std::span<const Value> a) -> Value {
                         std::vector<float> v;
                         if (auto* r = rigOf(self); r && !a.empty() && readFloatVector(a[0], v) && v.size() >= 2) {
                             r->stepX = v[0];
                             r->stepZ = v[1];
                         }
                         return ev::undefined();
                     })
            .rawProp("drive",
                     [](Value self, std::span<const Value>) -> Value {
                         auto* r = rigOf(self);
                         return ev::fromUtf8(r && r->drive == cr::CreatureRig::Drive::Free ? "free" : "walk");
                     },
                     [](Value self, std::span<const Value> a) -> Value {
                         if (auto* r = rigOf(self); r && !a.empty() && ev::isString(a[0]))
                             r->drive = ev::toUtf8(a[0]) == "free" ? cr::CreatureRig::Drive::Free : cr::CreatureRig::Drive::Walk;
                         return ev::undefined();
                     })
            .rawProp("feet", creatureFeet)
            .rawMethod("step", 1, creatureStep)
            .rawMethod("makeBody", 2, creatureMakeBody)
            .rawMethod("move", 1, creatureMove)
            .rawMethod("follow", 0, creatureFollow)
            .rawProp("body", creatureBodyInfo)
            .rawMethod("place", 3, [](Value self, std::span<const Value> a) -> Value {
                if (auto* r = rigOf(self)) r->place(argF(a, 0), argF(a, 1), argF(a, 2, r->yaw()));
                return self;
            })
            .rawMethod("shift", 2, [](Value self, std::span<const Value> a) -> Value {
                if (auto* r = rigOf(self)) r->shift(argF(a, 0), argF(a, 1));
                return self;
            })
            .rawMethod("setFree", 4, [](Value self, std::span<const Value> a) -> Value {
                if (auto* r = rigOf(self)) r->setFree({argF(a, 0), argF(a, 1), argF(a, 2)}, argF(a, 3, r->yaw()));
                return self;
            })
            .rawMethod("pose", 3, [](Value self, std::span<const Value> a) -> Value {
                auto* r = rigOf(self);
                if (!r || a.empty() || !ev::isString(a[0])) return self;
                if (!r->setPose(ev::toUtf8(a[0]), argF(a, 1, 1.0f), argF(a, 2, -1.0f)))
                    return ev::throwRangeError("Creature.pose: no pose '" + ev::toUtf8(a[0]) + "'");
                return self;
            })
            .rawMethod("poseRate", 2, [](Value self, std::span<const Value> a) -> Value {
                if (auto* r = rigOf(self); r && !a.empty() && ev::isString(a[0])) r->setPoseRate(ev::toUtf8(a[0]), argF(a, 1));
                return self;
            })
            .rawMethod("poseWeight", 1, [](Value self, std::span<const Value> a) -> Value {
                auto* r = rigOf(self);
                return ev::fromDouble(r && !a.empty() && ev::isString(a[0]) ? r->poseWeight(ev::toUtf8(a[0])) : 0.0);
            })
            .rawMethod("grounded", 3, [](Value self, std::span<const Value> a) -> Value {
                if (auto* r = rigOf(self)) r->setGrounded(static_cast<int>(argF(a, 1, -1.0f)), argF(a, 0, 1.0f), a.size() > 2 && ev::toBool(a[2]));
                return self;
            })
            .rawMethod("footRaise", 2, [](Value self, std::span<const Value> a) -> Value {
                if (auto* r = rigOf(self)) r->setFootRaise(static_cast<int>(argF(a, 0, -1.0f)), argF(a, 1));
                return self;
            })
            .rawMethod("footfalls", 0, creatureFootfalls)
            .rawMethod("boneWorld", 1, creatureBoneWorld)
            .rawMethod("setGround", 1, creatureSetGround)
            .rawMethod("optimizeGait", 1, creatureOptimizeGait)
            .install()
            .constructor());
    ns.set(ev::setProperty(ns.get(), "Creature", creature.get()));

    ev::Persistent ground(
        ev::bindClass<HostGroundCell>(true)
            .rawCtor(0, [](Value, std::span<const Value>) -> Value {
                return g_groundClass.createInstance(std::make_unique<HostGroundCell>());
            })
            .rawProp("patches", [](Value self, std::span<const Value>) -> Value {
                auto* gc = groundOf(self);
                return ev::fromDouble(gc ? static_cast<double>(gc->patches->size()) : 0.0);
            })
            .rawMethod("set", 7, groundSet)
            .rawMethod("remove", 1, [](Value self, std::span<const Value> a) -> Value {
                auto* gc = groundOf(self);
                return ev::fromBool(gc && !a.empty() && ev::isString(a[0]) && gc->patches->remove(ev::toUtf8(a[0])));
            })
            .rawMethod("clear", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* gc = groundOf(self)) gc->patches->clear();
                return self;
            })
            .rawMethod("heightAt", 2, groundHeightAt)
            .install()
            .constructor());
    ns.set(ev::setProperty(ns.get(), "Ground", ground.get()));
    installCreatureFlesh(broRoot);
}

void installCreatureFlesh(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "creature"));
    const Rooted fleshV(ev::makeFunction(fleshFn, 2));
    ns.set(ev::setProperty(ns.get(), "flesh", fleshV.get()));
}

}  // namespace bro::bronze_host
