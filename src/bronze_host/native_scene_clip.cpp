// native_scene_clip.cpp — AnimationPlayer & clip parsing bound onto `bro.animation.AnimationPlayer`.

#include "bronze_host/native_scene_internal.h"
#include "scene/clip_player.h"
#include "scene/scene_graph.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

ev::CallResult stringifyJson(Value vIn) {
    const ev::Persistent v(vIn);
    const ev::Persistent jsonVal(ev::globalValue("JSON").value);
    Value stringifyFn = ev::getProperty(jsonVal.get(), "stringify");
    const Value arg = v.get();
    return ev::call(stringifyFn, jsonVal.get(), std::span<const Value>(&arg, 1));
}

struct PropInfo {
    const char* name;
    scene::ClipProp prop;
    int stride;
};

constexpr PropInfo kClipProps[] = {
    {"position",   scene::ClipProp::Position,  3},
    {"rotation",   scene::ClipProp::Rotation,  4},
    {"quaternion", scene::ClipProp::Rotation,  4},
    {"scale",      scene::ClipProp::Scale,     3},
    {"opacity",    scene::ClipProp::Opacity,   1},
    {"color",      scene::ClipProp::Color,     3},
    {"fov",        scene::ClipProp::Fov,       1},
    {"intensity",  scene::ClipProp::Intensity, 1},
    {"range",      scene::ClipProp::Range,     1},
    {"emissive",   scene::ClipProp::Emissive,  1},
    {"metallic",   scene::ClipProp::Metallic,  1},
    {"roughness",  scene::ClipProp::Roughness, 1},
};

constexpr const char* kClipPropList =
    "position, rotation, quaternion, scale, opacity, color, fov, intensity, "
    "range, emissive, metallic, roughness";

const PropInfo* findClipProp(const std::string& name) {
    for (const auto& p : kClipProps) {
        if (name == p.name) return &p;
    }
    return nullptr;
}

bool readKeyVec3(Value v, bromath::Vec3& out) {
    if (ev::isNumber(v)) {
        float f = static_cast<float>(ev::toDouble(v));
        out = {f, f, f};
        return true;
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    double xyz[3] = {0, 0, 0};
    for (uint32_t i = 0; i < 3; ++i) {
        Value e = ev::getElement(arr.get(), i);
        if (!ev::isUndefined(e)) xyz[i] = ev::toDouble(e);
    }
    out = {static_cast<float>(xyz[0]), static_cast<float>(xyz[1]), static_cast<float>(xyz[2])};
    return true;
}

bool readKeyQuat(Value vIn, bromath::Quat& out) {
    if (ev::isNumber(vIn)) {
        out = bromath::qfromEuler(0.0f, 0.0f, static_cast<float>(ev::toDouble(vIn)));
        return true;
    }
    if (ev::isObject(vIn)) {
        const ev::Persistent v(vIn);
        Value lenV = ev::getProperty(v.get(), "length");
        if (ev::isNumber(lenV)) {
            double q[4] = {0, 0, 0, 1};
            for (uint32_t i = 0; i < 4; ++i) {
                Value elem = ev::getElement(v.get(), i);
                if (!ev::isUndefined(elem)) q[i] = ev::toDouble(elem);
            }
            out = bromath::qnorm({static_cast<float>(q[0]), static_cast<float>(q[1]),
                                  static_cast<float>(q[2]), static_cast<float>(q[3])});
            return true;
        }
        Value axisVal = ev::getProperty(v.get(), "axis");
        bromath::Vec3 axis;
        if (readKeyVec3(axisVal, axis)) {
            Value angVal = ev::getProperty(v.get(), "angle");
            double angle = ev::isNumber(angVal) ? ev::toDouble(angVal) : 0.0;
            out = bromath::qaxisAngle(axis, static_cast<float>(angle));
            return true;
        }
    }
    return false;
}

bool readKeyRotation(Value vIn, bromath::Quat& out) {
    const ev::Persistent v(vIn);
    if (ev::isObject(v.get())) {
        Value e = ev::getProperty(v.get(), "euler");
        if (!ev::isUndefined(e)) {
            bromath::Vec3 r;
            if (!readKeyVec3(e, r)) return false;
            out = bromath::qfromEuler(r);
            return true;
        }
    }
    return readKeyQuat(v.get(), out);
}

bool readKeyColor(Value vIn, bromath::Vec3& out) {
    const ev::Persistent v(vIn);
    float r = 1, g = 1, b = 1, a = 1;
    if (parseColorValue(v.get(), r, g, b, a)) {
        out = {r, g, b};
        return true;
    }
    return readKeyVec3(v.get(), out);
}

bool readKeyValue(Value v, const PropInfo& info, float* dst, std::string& err) {
    switch (info.prop) {
        case scene::ClipProp::Rotation: {
            bromath::Quat q;
            if (!readKeyRotation(v, q)) {
                err = "rotation key value must be a quaternion [x,y,z,w], {axis, angle}, {euler: [rx,ry,rz]}, or a number (Z radians)";
                return false;
            }
            dst[0] = q.x; dst[1] = q.y; dst[2] = q.z; dst[3] = q.w;
            return true;
        }
        case scene::ClipProp::Color: {
            bromath::Vec3 c;
            if (!readKeyColor(v, c)) {
                err = "color key value must be [r,g,b] (0-1) or a CSS color string";
                return false;
            }
            dst[0] = c.x; dst[1] = c.y; dst[2] = c.z;
            return true;
        }
        case scene::ClipProp::Position:
        case scene::ClipProp::Scale: {
            bromath::Vec3 p;
            if (!readKeyVec3(v, p)) {
                err = "key value must be [x,y,z] (or a number for a uniform splat)";
                return false;
            }
            dst[0] = p.x; dst[1] = p.y; dst[2] = p.z;
            return true;
        }
        default: {
            if (!ev::isNumber(v)) {
                err = std::string("'") + info.name + "' key value must be a number";
                return false;
            }
            dst[0] = static_cast<float>(ev::toDouble(v));
            if (info.prop == scene::ClipProp::Fov) dst[0] *= 3.14159265f / 180.0f;
            return true;
        }
    }
}

int32_t arrayLength(Value v) {
    Value lenVal = ev::getProperty(v, "length");
    return ev::isNumber(lenVal) ? satCast<int32_t>(ev::toDouble(lenVal)) : 0;
}

bool parsePropTrack(Value trackIn, scene::AnimationClip::PropTrack& out, std::string& err) {
    const ev::Persistent trackVal(trackIn);
    Value targetVal = ev::getProperty(trackVal.get(), "target");
    out.target = ev::isString(targetVal) ? ev::toUtf8(targetVal) : "";
    if (out.target.empty()) {
        err = "property track needs a non-empty 'target' node name";
        return false;
    }
    Value propVal = ev::getProperty(trackVal.get(), "property");
    std::string propName = ev::isString(propVal) ? ev::toUtf8(propVal) : "";
    const PropInfo* info = findClipProp(propName);
    if (!info) {
        err = "unknown property '" + propName + "' (supported: " + kClipPropList + ")";
        return false;
    }
    out.prop = info->prop;
    out.stride = info->stride;

    const ev::Persistent keysVal(ev::getProperty(trackVal.get(), "keys"));
    int32_t nKeys = ev::isObject(keysVal.get()) ? arrayLength(keysVal.get()) : 0;
    if (nKeys < 1) {
        err = "track '" + out.target + "." + propName + "' needs a non-empty 'keys' array";
        return false;
    }

    struct Parsed {
        float time;
        float value[4];
        scene::ClipInterp interp;
        scene::Tween::Ease ease;
    };
    std::vector<Parsed> keys(static_cast<size_t>(nKeys));

    for (int32_t i = 0; i < nKeys; ++i) {
        const ev::Persistent keyVal(ev::getElement(keysVal.get(), static_cast<uint32_t>(i)));
        Parsed& k = keys[static_cast<size_t>(i)];

        Value timeVal = ev::getProperty(keyVal.get(), "time");
        double time = ev::isNumber(timeVal) ? ev::toDouble(timeVal) : NAN;
        if (!std::isfinite(time) || time < 0.0) {
            err = "key " + std::to_string(i) + " of '" + out.target + "." + propName + "' needs a finite time >= 0";
            return false;
        }
        k.time = static_cast<float>(time);

        Value v = ev::getProperty(keyVal.get(), "value");
        if (!readKeyValue(v, *info, k.value, err)) {
            err = "key " + std::to_string(i) + " of '" + out.target + "." + propName + "': " + err;
            return false;
        }

        Value interpVal = ev::getProperty(keyVal.get(), "interp");
        std::string interp = ev::isString(interpVal) ? ev::toUtf8(interpVal) : "linear";
        if (interp == "linear")      k.interp = scene::ClipInterp::Linear;
        else if (interp == "step")   k.interp = scene::ClipInterp::Step;
        else if (interp == "cubic")  k.interp = scene::ClipInterp::Cubic;
        else {
            err = "unknown interp '" + interp + "' (use 'linear', 'step', or 'cubic')";
            return false;
        }

        Value easeVal = ev::getProperty(keyVal.get(), "ease");
        std::string ease = ev::isString(easeVal) ? ev::toUtf8(easeVal) : "linear";
        k.ease = scene::Tween::Ease::Linear;
        if (!scene::Tween::easeFromString(ease, k.ease)) {
            err = "unknown ease '" + ease + "'";
            return false;
        }
    }

    std::stable_sort(keys.begin(), keys.end(), [](const Parsed& a, const Parsed& b) {
        return a.time < b.time;
    });

    out.times.reserve(keys.size());
    out.values.reserve(keys.size() * static_cast<size_t>(out.stride));
    out.interps.reserve(keys.size());
    out.eases.reserve(keys.size());
    for (const Parsed& k : keys) {
        out.times.push_back(k.time);
        for (int c = 0; c < out.stride; ++c) out.values.push_back(k.value[c]);
        out.interps.push_back(k.interp);
        out.eases.push_back(k.ease);
    }
    return true;
}

bool parseEventTrack(Value trackIn, scene::AnimationClip::EventTrack& out, std::string& err) {
    const ev::Persistent trackVal(trackIn);
    const ev::Persistent keysVal(ev::getProperty(trackVal.get(), "keys"));
    int32_t nKeys = ev::isObject(keysVal.get()) ? arrayLength(keysVal.get()) : 0;
    if (nKeys < 1) {
        err = "event track needs a non-empty 'keys' array";
        return false;
    }
    out.keys.resize(static_cast<size_t>(nKeys));
    for (int32_t i = 0; i < nKeys; ++i) {
        const ev::Persistent keyVal(ev::getElement(keysVal.get(), static_cast<uint32_t>(i)));
        auto& k = out.keys[static_cast<size_t>(i)];

        Value timeVal = ev::getProperty(keyVal.get(), "time");
        double time = ev::isNumber(timeVal) ? ev::toDouble(timeVal) : NAN;
        Value nameVal = ev::getProperty(keyVal.get(), "name");
        k.name = ev::isString(nameVal) ? ev::toUtf8(nameVal) : "";
        if (!std::isfinite(time) || time < 0.0 || k.name.empty()) {
            err = "event key " + std::to_string(i) + " needs a finite time >= 0 and a non-empty 'name'";
            return false;
        }
        k.time = static_cast<float>(time);

        Value args = ev::getProperty(keyVal.get(), "args");
        if (!ev::isUndefined(args) && !ev::isNull(args)) {
            ev::CallResult jsonRes = stringifyJson(args);
            if (jsonRes.thrown || !ev::isString(jsonRes.value)) {
                err = "event key " + std::to_string(i) + ": args must be JSON-serializable";
                return false;
            }
            k.argsJson = ev::toUtf8(jsonRes.value);
        }
    }

    std::stable_sort(out.keys.begin(), out.keys.end(), [](const scene::AnimationClip::EventKey& a,
                                                         const scene::AnimationClip::EventKey& b) {
        return a.time < b.time;
    });
    return true;
}

bool parseClipDef(Value defIn, scene::AnimationClip& out, std::string& err) {
    if (!ev::isObject(defIn)) {
        err = "clipDef must be an object";
        return false;
    }
    const ev::Persistent def(defIn);

    Value loopVal = ev::getProperty(def.get(), "loop");
    std::string loop = ev::isString(loopVal) ? ev::toUtf8(loopVal) : "none";
    if (loop == "none")          out.loop = scene::AnimationClip::Loop::None;
    else if (loop == "loop")     out.loop = scene::AnimationClip::Loop::Loop;
    else if (loop == "pingpong") out.loop = scene::AnimationClip::Loop::PingPong;
    else {
        err = "unknown loop mode '" + loop + "' (use 'none', 'loop', or 'pingpong')";
        return false;
    }

    const ev::Persistent tracksVal(ev::getProperty(def.get(), "tracks"));
    int32_t nTracks = ev::isObject(tracksVal.get()) ? arrayLength(tracksVal.get()) : 0;
    if (nTracks < 1) {
        err = "clipDef needs a non-empty 'tracks' array";
        return false;
    }
    float maxKeyTime = 0.0f;
    for (int32_t i = 0; i < nTracks; ++i) {
        const ev::Persistent trackVal(ev::getElement(tracksVal.get(), static_cast<uint32_t>(i)));
        Value typeVal = ev::getProperty(trackVal.get(), "type");
        std::string type = ev::isString(typeVal) ? ev::toUtf8(typeVal) : "property";
        bool ok = false;
        if (type == "event") {
            scene::AnimationClip::EventTrack et;
            ok = parseEventTrack(trackVal.get(), et, err);
            if (ok) {
                if (!et.keys.empty()) maxKeyTime = std::max(maxKeyTime, et.keys.back().time);
                out.events.push_back(std::move(et));
            }
        } else if (type == "property") {
            scene::AnimationClip::PropTrack pt;
            ok = parsePropTrack(trackVal.get(), pt, err);
            if (ok) {
                if (!pt.times.empty()) maxKeyTime = std::max(maxKeyTime, pt.times.back());
                out.props.push_back(std::move(pt));
            }
        } else {
            err = "unknown track type '" + type + "' (use 'property' or 'event')";
        }
        if (!ok) {
            err = "track " + std::to_string(i) + ": " + err;
            return false;
        }
    }

    Value durVal = ev::getProperty(def.get(), "duration");
    if (ev::isNumber(durVal)) {
        double d = ev::toDouble(durVal);
        if (!std::isfinite(d) || d < 0.0) {
            err = "duration must be a finite number >= 0";
            return false;
        }
        out.duration = static_cast<float>(d);
    } else {
        out.duration = maxKeyTime;
    }
    return true;
}

HostClipPlayerCell* unwrapPlayer(Value self) {
    return static_cast<HostClipPlayerCell*>(g_clipPlayerClass.unwrap(self));
}

Value clipAddClip(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.animation.AnimationPlayer.prototype.addClip: name is required");
    if (args.size() < 2 || ev::isUndefined(args[1]))
        return ev::throwTypeError("bro.animation.AnimationPlayer.prototype.addClip: clip is required");
    const ev::Persistent selfP(self);
    const ev::Persistent clipVal(args[1]);
    std::string name = ev::toUtf8(args[0]);
    auto* c = unwrapPlayer(selfP.get());
    if (!c || !c->player()) return ev::throwTypeError("addClip: player destroyed");
    if (name.empty()) return ev::throwTypeError("addClip: name required");

    scene::AnimationClip clip;
    std::string err;
    if (!parseClipDef(clipVal.get(), clip, err)) {
        return ev::throwTypeError("addClip: " + err);
    }
    auto jsonRes = stringifyJson(clipVal.get());
    if (!jsonRes.thrown && ev::isString(jsonRes.value)) {
        clip.sourceJson = ev::toUtf8(jsonRes.value);
    }
    c->player()->addClip(name, std::make_shared<scene::AnimationClip>(std::move(clip)));
    return selfP.get();
}

Value clipClipDef(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.animation.AnimationPlayer.prototype.clipDef: name is required");
    auto* c = unwrapPlayer(self);
    if (!c || !c->player()) return ev::null();
    const auto* cl = c->player()->clip(ev::toUtf8(args[0]));
    if (!cl || cl->sourceJson.empty()) return ev::null();
    auto res = ev::parseJson(cl->sourceJson);
    return res.thrown ? ev::null() : res.value;
}

Value clipPlay(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.animation.AnimationPlayer.prototype.play: clipName is required");
    const ev::Persistent selfP(self);
    const ev::Persistent optsVal(args.size() > 1 ? args[1] : ev::undefined());
    std::string clipName = ev::toUtf8(args[0]);
    auto* c = unwrapPlayer(selfP.get());
    if (!c || !c->player() || !c->graph()) return ev::throwTypeError("play: player destroyed");
    if (clipName.empty()) return ev::throwTypeError("play: clipName required");

    scene::ClipPlayer::PlayOptions opts;
    if (ev::isObject(optsVal.get())) {
        Value spd = ev::getProperty(optsVal.get(), "speed");
        if (ev::isNumber(spd)) opts.speed = static_cast<float>(ev::toDouble(spd));
        Value from = ev::getProperty(optsVal.get(), "from");
        if (ev::isNumber(from)) opts.from = static_cast<float>(ev::toDouble(from));
        Value fade = ev::getProperty(optsVal.get(), "fade");
        if (ev::isNumber(fade)) opts.fade = static_cast<float>(ev::toDouble(fade));
    }
    std::string err;
    if (!c->player()->play(clipName, opts, *c->graph(), err)) {
        return ev::throwTypeError("play: " + err);
    }
    return selfP.get();
}

}  // namespace

Value makeClipPlayerValue(scene::SceneGraph* g) {
    if (!g) return ev::null();
    auto* player = g->createClipPlayer();
    if (!player) return ev::null();
    auto cell = std::make_unique<HostClipPlayerCell>();
    cell->token = g->livenessToken();
    cell->id = player->id();
    return g_clipPlayerClass.createInstance(std::move(cell));
}

void installClipPlayerClass(Value animNs) {
    ev::Persistent ns(animNs);
    ev::Persistent ctor(
        ev::bindClass<HostClipPlayerCell>(true)
            .rawCtor(0, [](Value, std::span<const Value>) -> Value {
                return ev::throwTypeError(
                    "bro.animation.AnimationPlayer is not constructible: instances come from the natives that return one");
            })
            .rawMethod("addClip", 2, clipAddClip)
            .rawMethod("clipDef", 1, clipClipDef)
            .rawMethod("play", 2, clipPlay)
            .rawMethod("pause", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapPlayer(self); c && c->player()) c->player()->pause();
                return ev::undefined();
            })
            .rawMethod("resume", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapPlayer(self); c && c->player()) c->player()->resume();
                return ev::undefined();
            })
            .rawMethod("stop", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapPlayer(self); c && c->player()) c->player()->stop();
                return ev::undefined();
            })
            .rawMethod("seek", 1, [](Value self, std::span<const Value> a) -> Value {
                if (a.empty() || ev::isUndefined(a[0]))
                    return ev::throwTypeError("bro.animation.AnimationPlayer.prototype.seek: time is required");
                if (auto* c = unwrapPlayer(self); c && c->player() && c->graph()) {
                    c->player()->seek(static_cast<float>(ev::toDouble(a[0])), *c->graph());
                }
                return ev::undefined();
            })
            .rawMethod("destroy", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapPlayer(self); c && c->graph()) c->graph()->destroyClipPlayer(c->id);
                return ev::undefined();
            })
            .rawProp("playing", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapPlayer(self);
                return ev::fromBool(c && c->player() && c->player()->playing());
            })
            .rawProp("currentClip", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapPlayer(self);
                return ev::fromUtf8((c && c->player()) ? c->player()->currentClip() : std::string{});
            })
            .rawProp("currentTime", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapPlayer(self);
                return ev::fromDouble((c && c->player()) ? c->player()->currentTime() : 0.0);
            })
            .rawProp("speed",
                [](Value self, std::span<const Value>) -> Value {
                    auto* c = unwrapPlayer(self);
                    return ev::fromDouble((c && c->player()) ? c->player()->speed() : 1.0);
                },
                [](Value self, std::span<const Value> a) -> Value {
                    if (auto* c = unwrapPlayer(self); c && c->player()) {
                        c->player()->setSpeed(static_cast<float>(a.empty() ? 0.0 : ev::toDouble(a[0])));
                    }
                    return ev::undefined();
                })
            .rawProp("onFinished",
                [](Value, std::span<const Value>) -> Value { return ev::undefined(); },
                [](Value self, std::span<const Value> a) -> Value {
                    auto* c = unwrapPlayer(self);
                    if (!c || !c->player()) return ev::undefined();
                    Value cb = a.empty() ? ev::undefined() : a[0];
                    if (ev::isFunction(cb)) {
                        auto fnRef = std::make_shared<ev::Persistent>(cb);
                        c->player()->setOnFinished([fnRef]() {
                            if (fnRef && ev::isFunction(fnRef->get())) {
                                ev::call(fnRef->get(), ev::undefined(), {});
                            }
                        });
                    } else {
                        c->player()->setOnFinished(nullptr);
                    }
                    return ev::undefined();
                })
            .rawProp("onEvent",
                [](Value, std::span<const Value>) -> Value { return ev::undefined(); },
                [](Value self, std::span<const Value> a) -> Value {
                    auto* c = unwrapPlayer(self);
                    if (!c || !c->player()) return ev::undefined();
                    Value cb = a.empty() ? ev::undefined() : a[0];
                    if (ev::isFunction(cb)) {
                        auto fnRef = std::make_shared<ev::Persistent>(cb);
                        c->player()->setOnEvent([fnRef](const std::string& name, const std::string& argsJson) {
                            if (fnRef && ev::isFunction(fnRef->get())) {
                                ev::Persistent nameVal(ev::fromUtf8(name));
                                ev::Persistent argsVal(ev::undefined());
                                if (!argsJson.empty()) {
                                    auto r = ev::parseJson(argsJson);
                                    if (!r.thrown) argsVal.set(r.value);
                                }
                                const Value argv[2] = {nameVal.get(), argsVal.get()};
                                ev::call(fnRef->get(), ev::undefined(), std::span<const Value>(argv, 2));
                            }
                        });
                    } else {
                        c->player()->setOnEvent(nullptr);
                    }
                    return ev::undefined();
                })
            .install()
            .constructor());

    ns.set(ev::setProperty(ns.get(), "AnimationPlayer", ctor.get()));
}

}  // namespace bro::bronze_host
