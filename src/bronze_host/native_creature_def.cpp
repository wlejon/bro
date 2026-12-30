// native_creature_def.cpp — a creature's definition read from the options
// `scene.createCreature` takes (docs/creature-api.js) into a CreatureDef.

#include "bronze_host/native_creature.h"

#include "bronze_host/host_rooted.h"
#include "bronze_host/host_values.h"

#include <cmath>

namespace bro::bronze_host {

namespace cr = scene::creature;

namespace {

bool num(Value o, const char* key, float& dst) {
    Value v = ev::getProperty(o, key);
    if (!ev::isNumber(v)) return false;
    const double d = ev::toDouble(v);
    if (!std::isfinite(d)) return false;
    dst = static_cast<float>(d);
    return true;
}

bool vec3(Value v, cr::Vec3& out) {
    std::vector<float> f;
    if (!readFloatVector(v, f) || f.size() < 3) return false;
    out = {f[0], f[1], f[2]};
    return true;
}

uint32_t lengthOf(Value arr) {
    if (!ev::isObject(arr)) return 0;
    Value lenV = ev::getProperty(arr, "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) return 0;
    return len;
}

// A bone named, or numbered: its index, or -1 (with *err set).
int boneRef(const cr::CreatureDef& d, Value v, std::string* err, const char* what) {
    int b = -1;
    if (ev::isString(v)) b = cr::findBone(d, ev::toUtf8(v));
    else if (ev::isNumber(v)) b = static_cast<int>(ev::toDouble(v));
    if (b < 0 || b >= static_cast<int>(d.bones.size())) {
        if (err) *err = std::string(what) + ": no such bone" + (ev::isString(v) ? " '" + ev::toUtf8(v) + "'" : "");
        return -1;
    }
    return b;
}

bool readBones(Value arr, cr::CreatureDef& d, std::string* err) {
    const uint32_t n = lengthOf(arr);
    if (n == 0) { *err = "'bones' is required: [{ name, at, parent }]"; return false; }
    std::vector<ev::Persistent> parents;
    for (uint32_t i = 0; i < n; ++i) {
        const Rooted item(ev::getElement(arr, i));
        cr::BoneDef b;
        Value nameV, atV, parentV;
        if (hostIsArray(item)) {   // [name, [x, y, z], parent]
            nameV = ev::getElement(item, 0);
            atV = ev::getElement(item, 1);
            parentV = ev::getElement(item, 2);
        } else if (ev::isObject(item)) {
            nameV = ev::getProperty(item, "name");
            atV = ev::getProperty(item, "at");
            parentV = ev::getProperty(item, "parent");
        } else {
            *err = "bone " + std::to_string(i) + " is neither [name, at, parent] nor { name, at, parent }";
            return false;
        }
        if (!ev::isString(nameV) || !vec3(atV, b.rest)) {
            *err = "bone " + std::to_string(i) + " needs a name and where it rests ([x, y, z])";
            return false;
        }
        b.name = ev::toUtf8(nameV);
        d.bones.push_back(std::move(b));
        parents.emplace_back(parentV);
    }
    for (uint32_t i = 0; i < n; ++i) {
        Value p = parents[i].get();
        if (ev::isUndefined(p) || ev::isNull(p) || (ev::isNumber(p) && ev::toDouble(p) < 0)) continue;
        int b = boneRef(d, p, err, ("bone '" + d.bones[i].name + "' parent").c_str());
        if (b < 0) return false;
        d.bones[i].parent = b;
    }
    return true;
}

bool readBoneList(Value arr, const cr::CreatureDef& d, std::vector<int>& out, std::string* err, const char* what) {
    const uint32_t n = lengthOf(arr);
    for (uint32_t i = 0; i < n; ++i) {
        int b = boneRef(d, ev::getElement(arr, i), err, what);
        if (b < 0) return false;
        out.push_back(b);
    }
    return true;
}

bool readLegs(Value arr, cr::CreatureDef& d, std::string* err) {
    const uint32_t n = lengthOf(arr);
    for (uint32_t i = 0; i < n; ++i) {
        const Rooted item(ev::getElement(arr, i));
        cr::LegDef l;
        if (!readBoneList(ev::getProperty(item, "bones"), d, l.bones, err, "leg")) return false;
        num(item, "lean", l.lean);
        num(item, "fold", l.fold);
        num(item, "footFold", l.footFold);
        num(item, "footLevel", l.footLevel);
        num(item, "slide", l.slide);
        num(item, "out", l.out);
        d.legs.push_back(std::move(l));
    }
    return true;
}

bool readGaits(Value arr, cr::CreatureDef& d, std::string* err) {
    const uint32_t n = lengthOf(arr);
    for (uint32_t i = 0; i < n; ++i) {
        const Rooted item(ev::getElement(arr, i));
        cr::GaitDef g;
        if (Value v = ev::getProperty(item, "name"); ev::isString(v)) g.name = ev::toUtf8(v);
        num(item, "speed", g.speed);
        g.from = g.speed;
        num(item, "from", g.from);
        num(item, "duty", g.duty);
        num(item, "lift", g.lift);
        num(item, "fold", g.fold);
        num(item, "bob", g.bob);
        readFloatVector(ev::getProperty(item, "phases"), g.phases);
        std::vector<float> s;
        if (readFloatVector(ev::getProperty(item, "stride"), s) && !s.empty()) {
            g.stride[0] = s[0];
            g.stride[1] = s.size() > 1 ? s[1] : 0.0f;
        }
        d.gaits.push_back(std::move(g));
    }
    for (size_t i = 1; i < d.gaits.size(); ++i) {
        if (d.gaits[i].speed < d.gaits[i - 1].speed) { *err = "gaits go from the slowest to the fastest"; return false; }
    }
    return true;
}

bool readPoses(Value arr, cr::CreatureDef& d, std::string* err) {
    const uint32_t n = lengthOf(arr);
    for (uint32_t i = 0; i < n; ++i) {
        const Rooted item(ev::getElement(arr, i));
        cr::PoseDef p;
        Value nameV = ev::getProperty(item, "name");
        if (!ev::isString(nameV)) { *err = "pose " + std::to_string(i) + " needs a name"; return false; }
        p.name = ev::toUtf8(nameV);
        num(item, "rate", p.rate);
        num(item, "ease", p.ease);
        num(item, "weight", p.weight);
        if (Value fo = ev::getProperty(item, "follow"); ev::isObject(fo)) {
            const Rooted follow(fo);
            if (Value gv = ev::getProperty(follow, "gait"); ev::isString(gv)) {
                const std::string gname = ev::toUtf8(gv);
                for (size_t gi = 0; gi < d.gaits.size(); ++gi) if (d.gaits[gi].name == gname) p.followGait = static_cast<int>(gi);
                if (p.followGait < 0) { *err = "pose '" + p.name + "' follows a gait it has not: '" + gname + "'"; return false; }
            }
            num(follow, "speed", p.followSpeed);
        }
        if (Value ck = ev::getProperty(item, "clock"); ev::isString(ck)) p.clockCycle = ev::toUtf8(ck) == "cycle";
        const Rooted bones(ev::getProperty(item, "bones"));
        const uint32_t m = lengthOf(bones);
        for (uint32_t j = 0; j < m; ++j) {
            const Rooted e(ev::getElement(bones, j));
            cr::PoseBone pb;
            pb.bone = boneRef(d, ev::getProperty(e, "bone"), err, ("pose '" + p.name + "'").c_str());
            if (pb.bone < 0) return false;
            vec3(ev::getProperty(e, "rot"), pb.rot);
            vec3(ev::getProperty(e, "swing"), pb.swing);
            vec3(ev::getProperty(e, "phase"), pb.swingPhase);
            vec3(ev::getProperty(e, "offset"), pb.offset);
            Value sc = ev::getProperty(e, "scale");
            if (ev::isNumber(sc)) {
                const float s = static_cast<float>(ev::toDouble(sc));
                pb.scale = {s, s, s};
                pb.scaled = true;
            } else if (vec3(sc, pb.scale)) {
                pb.scaled = true;
            }
            p.bones.push_back(pb);
        }
        d.poses.push_back(std::move(p));
    }
    return true;
}

bool readLook(Value o, cr::CreatureDef& d, std::string* err) {
    if (!ev::isObject(o)) return true;
    if (!readBoneList(ev::getProperty(o, "bones"), d, d.look.bones, err, "look")) return false;
    readFloatVector(ev::getProperty(o, "share"), d.look.share);
    if (d.look.share.empty()) d.look.share.assign(d.look.bones.size(), d.look.bones.empty() ? 0.0f : 1.0f / d.look.bones.size());
    num(o, "maxYaw", d.look.maxYaw);
    num(o, "maxPitch", d.look.maxPitch);
    num(o, "ease", d.look.ease);
    return true;
}

bool readSprings(Value arr, cr::CreatureDef& d, std::string* err) {
    const uint32_t n = lengthOf(arr);
    for (uint32_t i = 0; i < n; ++i) {
        const Rooted item(ev::getElement(arr, i));
        cr::SpringDef s;
        s.bone = boneRef(d, ev::getProperty(item, "bone"), err, "spring");
        if (s.bone < 0) return false;
        if (!vec3(ev::getProperty(item, "tip"), s.tip)) {
            // The tip: its first child's rest point, else a little past its own.
            s.tip = d.bones[s.bone].rest + cr::Vec3{0, 0, -0.1f};
            for (size_t c = 0; c < d.bones.size(); ++c)
                if (d.bones[c].parent == s.bone) { s.tip = d.bones[c].rest; break; }
        }
        num(item, "stiffness", s.stiffness);
        num(item, "damping", s.damping);
        num(item, "gravity", s.gravity);
        num(item, "drag", s.drag);
        num(item, "most", s.most);
        vec3(ev::getProperty(item, "toward"), s.toward);
        d.springs.push_back(s);
    }
    return true;
}

bool readTwitches(Value arr, cr::CreatureDef& d, std::string* err) {
    const uint32_t n = lengthOf(arr);
    for (uint32_t i = 0; i < n; ++i) {
        const Rooted item(ev::getElement(arr, i));
        cr::TwitchDef t;
        t.bone = boneRef(d, ev::getProperty(item, "bone"), err, "twitch");
        if (t.bone < 0) return false;
        vec3(ev::getProperty(item, "amp"), t.amp);
        num(item, "rate", t.rate);
        num(item, "seed", t.seed);
        d.twitches.push_back(t);
    }
    return true;
}

}  // namespace

bool readCreatureDef(Value opts, cr::CreatureDef& d, std::string* err) {
    if (!readBones(ev::getProperty(opts, "bones"), d, err)) return false;
    if (Value r = ev::getProperty(opts, "root"); !ev::isUndefined(r)) {
        d.root = boneRef(d, r, err, "root");
        if (d.root < 0) return false;
    }
    if (!readLegs(ev::getProperty(opts, "legs"), d, err)) return false;
    if (!readGaits(ev::getProperty(opts, "gaits"), d, err)) return false;
    if (!readPoses(ev::getProperty(opts, "poses"), d, err)) return false;
    if (!readLook(ev::getProperty(opts, "look"), d, err)) return false;
    if (!readSprings(ev::getProperty(opts, "springs"), d, err)) return false;
    if (!readTwitches(ev::getProperty(opts, "twitches"), d, err)) return false;
    num(opts, "accel", d.accel);
    num(opts, "pitchFollow", d.pitchFollow);
    num(opts, "rollFollow", d.rollFollow);
    num(opts, "bodyEase", d.bodyEase);
    num(opts, "sink", d.sink);
    num(opts, "dip", d.dip);
    num(opts, "pitchGyration", d.pitchGyration);
    num(opts, "foreLoad", d.foreLoad);
    num(opts, "headSteady", d.headSteady);
    num(opts, "headNod", d.headNod);
    num(opts, "farDistance", d.farDistance);
    float every = static_cast<float>(d.farEvery);
    if (num(opts, "farEvery", every)) d.farEvery = std::max(1, static_cast<int>(every));
    return true;
}

}  // namespace bro::bronze_host
