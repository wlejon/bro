// native_scene_node_anim.cpp — SkinnedMeshNode skeletal animation, clips, blend
// spaces, layers, state machine, root motion, and playback controls on SceneNode.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_values.h"
#include "scene/animation_player.h"
#include "scene/nodes/particle_node.h"
#include "scene/nodes/particles3d_node.h"
#include "scene/nodes/sprite_node.h"

#include <bromesh/api.h>
#include <json.hpp>

#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

using json = nlohmann::json;

scene::SkinnedMeshNode* skinnedMeshOf(scene::SceneNode* n) {
    if (!n || n->type() != scene::SceneNode::Type::Mesh) return nullptr;
    return static_cast<scene::MeshNode*>(n)->asSkinnedMesh();
}

void parsePlayOptions(Value optsVal, scene::AnimationPlayer::PlayOptions& opts) {
    if (!ev::isObject(optsVal)) return;
    const ev::Persistent o(optsVal);

    Value loopV = ev::getProperty(o.get(), "loop");
    if (!ev::isUndefined(loopV)) opts.loop = ev::toBool(loopV);

    Value speedV = ev::getProperty(o.get(), "speed");
    if (ev::isNumber(speedV)) opts.speed = static_cast<float>(ev::toDouble(speedV));

    Value fadeV = ev::getProperty(o.get(), "fadeTime");
    if (ev::isUndefined(fadeV)) fadeV = ev::getProperty(o.get(), "fade");
    if (ev::isNumber(fadeV)) opts.fadeTime = static_cast<float>(ev::toDouble(fadeV));

    Value weightV = ev::getProperty(o.get(), "weight");
    if (ev::isNumber(weightV)) opts.weight = static_cast<float>(ev::toDouble(weightV));

    Value maskV = ev::getProperty(o.get(), "mask");
    if (ev::isObject(maskV)) {
        std::vector<float> tmp;
        if (readFloatVector(maskV, tmp)) {
            opts.mask.reserve(tmp.size());
            for (float f : tmp) opts.mask.push_back(static_cast<uint8_t>(satCast<int32_t>(f)));
        }
    }
}

std::vector<scene::AnimationPlayer::BlendSpacePoint> parseBlendSpacePoints(Value clipsVal, bool is2D) {
    std::vector<scene::AnimationPlayer::BlendSpacePoint> pts;
    if (!ev::isObject(clipsVal)) return pts;
    const ev::Persistent arr(clipsVal);
    Value lenV = ev::getProperty(arr.get(), "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) return pts;
    for (uint32_t i = 0; i < len; ++i) {
        Value item = ev::getElement(arr.get(), i);
        if (!ev::isObject(item)) continue;
        const ev::Persistent itemP(item);
        scene::AnimationPlayer::BlendSpacePoint pt;
        Value clipV = ev::getProperty(itemP.get(), "clip");
        if (ev::isString(clipV)) pt.clip = ev::toUtf8(clipV);
        Value posV = ev::getProperty(itemP.get(), "pos");
        if (is2D) {
            std::vector<float> p;
            if (readFloatVector(posV, p) && p.size() >= 2) {
                pt.pos[0] = p[0];
                pt.pos[1] = p[1];
            }
        } else if (ev::isNumber(posV)) {
            pt.pos[0] = static_cast<float>(ev::toDouble(posV));
        }
        Value tsV = ev::getProperty(itemP.get(), "timescale");
        if (ev::isNumber(tsV)) pt.timescale = static_cast<float>(ev::toDouble(tsV));
        pts.push_back(std::move(pt));
    }
    return pts;
}

Value nodeAddBlendSpace(Value self, std::span<const Value> args, bool is2D) {
    if (args.size() < 2 || ev::isUndefined(args[0]) || ev::isUndefined(args[1])) {
        return ev::throwTypeError("name and clips are required");
    }
    const char* fn = is2D ? "addBlendSpace2D" : "addBlendSpace1D";
    requireSkinnedMesh(unwrapSceneNode(self), fn);
    auto* sm = skinnedMeshOf(unwrapSceneNode(self));
    if (!sm) return self;
    std::string name = ev::toUtf8(args[0]);
    auto pts = parseBlendSpacePoints(args[1], is2D);
    if (pts.empty()) {
        return ev::throwTypeError(std::string(fn) + ": no points provided");
    }
    bool ok = is2D ? sm->ensurePlayer().addBlendSpace2D(name, pts)
                   : sm->ensurePlayer().addBlendSpace1D(name, pts);
    if (!ok) {
        return ev::throwTypeError(std::string(fn) + ": failed (unknown clip or invalid points)");
    }
    return self;
}

Value nodeBlendState(Value self, std::span<const Value>) {
    auto* sm = skinnedMeshOf(unwrapSceneNode(self));
    if (!sm || !sm->player()) return ev::createObject();
    auto bs = sm->player()->blendState();

    ev::Persistent clipsArr(hostArrayOf(bs.clips.size(), [&bs](size_t i) {
        ev::ObjectBuilder cb;
        cb.set("name", ev::fromUtf8(bs.clips[i].name));
        cb.set("weight", ev::fromDouble(bs.clips[i].weight));
        return cb.get();
    }));
    ev::Persistent layersArr(hostArrayOf(bs.layers.size(), [&bs](size_t i) {
        ev::ObjectBuilder lb;
        lb.set("slot", ev::fromDouble(bs.layers[i].slot));
        lb.set("name", ev::fromUtf8(bs.layers[i].name));
        lb.set("weight", ev::fromDouble(bs.layers[i].weight));
        lb.set("phase", ev::fromDouble(bs.layers[i].phase));
        return lb.get();
    }));

    ev::ObjectBuilder out;
    out.set("phase", ev::fromDouble(bs.phase));
    out.set("state", bs.state.empty() ? ev::null() : ev::fromUtf8(bs.state));
    out.set("clips", clipsArr.get());
    out.set("layers", layersArr.get());
    if (bs.hasPos) {
        ev::Persistent posArr(bs.is2D ? makeSceneNumArray({bs.pos[0], bs.pos[1]})
                                      : makeSceneNumArray({bs.pos[0]}));
        out.set("pos", posArr.get());
    }
    return out.get();
}

Value nodePlayLayer(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.playLayer: layer is required");
    if (args.size() < 2 || ev::isUndefined(args[1]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.playLayer: clipName is required");
    auto* sm = skinnedMeshOf(unwrapSceneNode(self));
    if (!sm) return ev::throwTypeError("playLayer: node is not a SkinnedMeshNode");
    int32_t layer = satCast<int32_t>(ev::toDouble(args[0]));
    if (layer < 0 || layer >= scene::AnimationPlayer::kMaxLayers)
        return ev::throwTypeError("playLayer: layer slot out of range [0, 7]");
    auto* player = sm->player();
    if (!player || !player->skeleton())
        return ev::throwTypeError("playLayer: mesh has no skeleton assigned");
    std::string clipName = ev::toUtf8(args[1]);
    if (player->hasBlendSpace(clipName))
        return ev::throwTypeError("playLayer: blend spaces are base-track only");
    if (!player->hasClip(clipName))
        return ev::throwTypeError("playLayer: unknown clip '" + clipName + "'");
    scene::AnimationPlayer::PlayOptions opts;
    if (args.size() >= 3) {
        if (ev::isNumber(args[2])) opts.weight = static_cast<float>(ev::toDouble(args[2]));
        else parsePlayOptions(args[2], opts);
    }
    if (!player->playLayer(layer, clipName, opts))
        return ev::throwTypeError("playLayer: failed");
    return self;
}

Value nodeAddStateMachine(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.addStateMachine: def is required");
    auto* sm = skinnedMeshOf(unwrapSceneNode(self));
    if (!sm) return ev::throwTypeError("addStateMachine: node is not a SkinnedMeshNode");

    scene::AnimationPlayer::StateMachineDef def;
    if (ev::isString(args[0])) {
        std::string s = ev::toUtf8(args[0]);
        if (s.empty()) return ev::throwTypeError("addStateMachine: definition required");
        auto j = json::parse(s, nullptr, false);
        if (j.is_discarded() || !j.is_object())
            return ev::throwTypeError("addStateMachine: invalid JSON definition");
        def.initial = j.value("initial", "");
        if (j.contains("states") && j["states"].is_array()) {
            for (const auto& st : j["states"]) {
                scene::AnimationPlayer::StateDef sd;
                sd.name = st.value("name", "");
                sd.source = st.value("source", "");
                sd.speed = st.value("speed", 1.0f);
                sd.loop = st.value("loop", true);
                def.states.push_back(sd);
            }
        }
        if (j.contains("transitions") && j["transitions"].is_array()) {
            for (const auto& tr : j["transitions"]) {
                scene::AnimationPlayer::TransitionDef td;
                td.from = tr.value("from", "");
                td.to = tr.value("to", "");
                td.fade = tr.value("fade", 0.0f);
                td.autoAdvance = tr.value("autoAdvance", false);
                td.syncPhase = tr.value("syncPhase", false);
                def.transitions.push_back(td);
            }
        }
    } else if (ev::isObject(args[0])) {
        const ev::Persistent d(args[0]);
        Value initV = ev::getProperty(d.get(), "initial");
        if (ev::isString(initV)) def.initial = ev::toUtf8(initV);

        const ev::Persistent statesV(ev::getProperty(d.get(), "states"));
        if (ev::isObject(statesV.get())) {
            Value lenV = ev::getProperty(statesV.get(), "length");
            uint32_t len = 0;
            if (ev::isNumber(lenV) && lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) {
                for (uint32_t i = 0; i < len; ++i) {
                    const ev::Persistent st(ev::getElement(statesV.get(), i));
                    if (!ev::isObject(st.get())) continue;
                    scene::AnimationPlayer::StateDef sd;
                    Value nv = ev::getProperty(st.get(), "name");
                    Value sv = ev::getProperty(st.get(), "source");
                    Value spv = ev::getProperty(st.get(), "speed");
                    Value lv = ev::getProperty(st.get(), "loop");
                    if (ev::isString(nv)) sd.name = ev::toUtf8(nv);
                    if (ev::isString(sv)) sd.source = ev::toUtf8(sv);
                    if (ev::isNumber(spv)) sd.speed = static_cast<float>(ev::toDouble(spv));
                    if (!ev::isUndefined(lv)) sd.loop = ev::toBool(lv);
                    def.states.push_back(std::move(sd));
                }
            }
        }

        const ev::Persistent transV(ev::getProperty(d.get(), "transitions"));
        if (ev::isObject(transV.get())) {
            Value lenV = ev::getProperty(transV.get(), "length");
            uint32_t len = 0;
            if (ev::isNumber(lenV) && lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) {
                for (uint32_t i = 0; i < len; ++i) {
                    const ev::Persistent tr(ev::getElement(transV.get(), i));
                    if (!ev::isObject(tr.get())) continue;
                    scene::AnimationPlayer::TransitionDef td;
                    Value fv = ev::getProperty(tr.get(), "from");
                    Value tv = ev::getProperty(tr.get(), "to");
                    Value fadeV = ev::getProperty(tr.get(), "fade");
                    Value aaV = ev::getProperty(tr.get(), "autoAdvance");
                    Value spV = ev::getProperty(tr.get(), "syncPhase");
                    if (ev::isString(fv)) td.from = ev::toUtf8(fv);
                    if (ev::isString(tv)) td.to = ev::toUtf8(tv);
                    if (ev::isNumber(fadeV)) td.fade = static_cast<float>(ev::toDouble(fadeV));
                    if (!ev::isUndefined(aaV)) td.autoAdvance = ev::toBool(aaV);
                    if (!ev::isUndefined(spV)) td.syncPhase = ev::toBool(spV);
                    def.transitions.push_back(std::move(td));
                }
            }
        }
    } else {
        return ev::throwTypeError("addStateMachine: invalid JSON definition");
    }

    std::string err;
    if (!sm->ensurePlayer().setStateMachine(def, &err)) {
        return ev::throwTypeError("addStateMachine: " + err);
    }
    return self;
}

Value nodeSetRootMotion(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.setRootMotion: opts is required");
    auto* sm = skinnedMeshOf(unwrapSceneNode(self));
    if (!sm) return ev::throwTypeError("setRootMotion: node is not a SkinnedMeshNode");
    scene::AnimationPlayer::RootMotionOptions opts;
    if (ev::isBool(args[0])) {
        opts.enabled = ev::toBool(args[0]);
    } else if (ev::isObject(args[0])) {
        const ev::Persistent o(args[0]);
        Value enV = ev::getProperty(o.get(), "enabled");
        opts.enabled = ev::isUndefined(enV) ? true : ev::toBool(enV);
        Value boneV = ev::getProperty(o.get(), "bone");
        if (ev::isString(boneV)) opts.boneName = ev::toUtf8(boneV);
        else if (ev::isNumber(boneV)) opts.bone = satCast<int>(ev::toDouble(boneV));
        Value eyV = ev::getProperty(o.get(), "extractY");
        if (!ev::isUndefined(eyV)) opts.extractY = ev::toBool(eyV);
    }
    auto* player = sm->player();
    if (opts.enabled && (!player || !player->skeleton()))
        return ev::throwTypeError("setRootMotion before setSkeleton throws");
    if (!sm->ensurePlayer().setRootMotion(opts))
        return ev::throwTypeError("setRootMotion: failed (unknown or out-of-range bone)");
    return self;
}

void requirePlayable(scene::SceneNode* n, const char* fn) {
    if (!skinnedMeshOf(n))
        requireNodeType(n, fn, {scene::SceneNode::Type::Sprite, scene::SceneNode::Type::Particles,
                                scene::SceneNode::Type::Particles3D});
}

Value nodePlay(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n) return self;
    requirePlayable(n, "play");
    std::string clipName = (!args.empty() && !ev::isUndefined(args[0])) ? ev::toUtf8(args[0]) : std::string{};
    if (n->type() == scene::SceneNode::Type::Sprite) {
        if (!clipName.empty()) static_cast<scene::SpriteNode*>(n)->play(clipName);
    } else if (n->type() == scene::SceneNode::Type::Particles) {
        static_cast<scene::ParticleNode*>(n)->play();
    } else if (n->type() == scene::SceneNode::Type::Particles3D) {
        static_cast<scene::Particles3DNode*>(n)->play();
    } else if (auto* sm = skinnedMeshOf(n)) {
        auto* player = sm->player();
        if (!player || !player->skeleton()) {
            return ev::throwTypeError("play before setSkeleton/addClip throws");
        }
        if (!clipName.empty()) {
            if (!player->hasClip(clipName) && !player->hasBlendSpace(clipName)) {
                return ev::throwTypeError("play: unknown clip '" + clipName + "'");
            }
            scene::AnimationPlayer::PlayOptions opts;
            if (args.size() >= 2) parsePlayOptions(args[1], opts);
            player->play(clipName, opts);
        }
    }
    return self;
}

Value nodeStop(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n) return self;
    if (n->type() == scene::SceneNode::Type::Sprite) {
        static_cast<scene::SpriteNode*>(n)->stop();
    } else if (n->type() == scene::SceneNode::Type::Particles) {
        static_cast<scene::ParticleNode*>(n)->stop();
    } else if (n->type() == scene::SceneNode::Type::Particles3D) {
        static_cast<scene::Particles3DNode*>(n)->stop();
    } else if (auto* sm = skinnedMeshOf(n)) {
        if (sm->player()) {
            float fadeTime = 0.0f;
            if (!args.empty()) {
                if (ev::isNumber(args[0])) {
                    fadeTime = static_cast<float>(ev::toDouble(args[0]));
                } else if (ev::isObject(args[0])) {
                    const ev::Persistent o(args[0]);
                    Value fv = ev::getProperty(o.get(), "fadeTime");
                    if (ev::isUndefined(fv)) fv = ev::getProperty(o.get(), "fade");
                    if (ev::isNumber(fv)) fadeTime = static_cast<float>(ev::toDouble(fv));
                }
            }
            sm->player()->stop(fadeTime);
        }
    }
    return self;
}

void setNodePausedState(scene::SceneNode* n, bool pause) {
    if (!n) return;
    if (auto* sm = skinnedMeshOf(n)) {
        if (sm->player()) {
            if (pause) sm->player()->pause();
            else sm->player()->resume();
        }
    } else if (n->type() == scene::SceneNode::Type::Particles3D) {
        static_cast<scene::Particles3DNode*>(n)->setPaused(pause);
    }
}

bool getNodePausedState(scene::SceneNode* n) {
    if (!n) return false;
    if (n->type() == scene::SceneNode::Type::Particles3D)
        return static_cast<scene::Particles3DNode*>(n)->paused();
    if (auto* sm = skinnedMeshOf(n))
        return sm->player() && sm->player()->isPaused();
    return false;
}

bool getNodePlayingState(scene::SceneNode* n) {
    if (!n) return false;
    switch (n->type()) {
        case scene::SceneNode::Type::Particles3D:
            return static_cast<scene::Particles3DNode*>(n)->isPlaying();
        case scene::SceneNode::Type::Particles:
            return static_cast<scene::ParticleNode*>(n)->isPlaying();
        case scene::SceneNode::Type::Sprite:
            return static_cast<scene::SpriteNode*>(n)->isPlaying();
        case scene::SceneNode::Type::Mesh: {
            auto* sm = static_cast<scene::MeshNode*>(n)->asSkinnedMesh();
            return sm && sm->player() && sm->player()->isPlaying();
        }
        default:
            return false;
    }
}

Value getCallbackProp(Value self, const char* slotKey) {
    return ev::isObject(self) ? ev::getProperty(self, slotKey) : ev::undefined();
}

void storeCallbackProp(Value self, const char* slotKey, Value v) {
    if (!ev::isObject(self)) return;
    const ev::Persistent selfP(self);
    const ev::Persistent valP(v);
    ev::setProperty(selfP.get(), slotKey, valP.get());
}

}  // namespace

void installSceneNodeAnimMethods(ev::ClassBinding<HostSceneNodeCell>& sn) {
    sn.rawMethod("setSkeleton", 1, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0])) return ev::throwTypeError("skeleton is required");
        requireSkinnedMesh(unwrapSceneNode(self), "setSkeleton");
        const auto* sk = bromesh::api::skeletonOf(args[0]);
        if (!sk) return ev::throwTypeError("setSkeleton: skeleton is not a Skeleton (bro.mesh)");
        if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)))
            sm->ensurePlayer().setSkeleton(std::make_shared<bromesh::Skeleton>(*sk));
        return self;
    });
    sn.rawMethod("addClip", 2, [](Value self, std::span<const Value> args) -> Value {
        if (args.size() < 2 || ev::isUndefined(args[0]) || ev::isUndefined(args[1])) {
            return ev::throwTypeError("name and anim are required");
        }
        requireSkinnedMesh(unwrapSceneNode(self), "addClip");
        const std::string name = ev::toUtf8(args[0]);
        const auto* a = bromesh::api::animationOf(args[1]);
        if (!a) return ev::throwTypeError("addClip: anim is not an Animation (bro.mesh)");
        if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)))
            sm->ensurePlayer().addClip(name, std::make_shared<bromesh::Animation>(*a));
        return self;
    });
    sn.rawMethod("getBoneWorldMatrix", 1, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0])) return ev::throwTypeError("bone is required");
        requireSkinnedMesh(unwrapSceneNode(self), "getBoneWorldMatrix");
        auto* sm = skinnedMeshOf(unwrapSceneNode(self));
        if (!sm || !sm->player()) return ev::null();
        float mat[16];
        bool ok = false;
        if (ev::isNumber(args[0])) {
            ok = sm->player()->boneWorldMatrix(satCast<int32_t>(ev::toDouble(args[0])), mat);
        } else if (ev::isString(args[0])) {
            ok = sm->player()->boneWorldMatrix(ev::toUtf8(args[0]), mat);
        }
        return ok ? makeFloat32Array(mat, 16) : ev::null();
    });
    sn.rawMethod("addBlendSpace1D", 2, [](Value s, std::span<const Value> a) { return nodeAddBlendSpace(s, a, false); });
    sn.rawMethod("addBlendSpace2D", 2, [](Value s, std::span<const Value> a) { return nodeAddBlendSpace(s, a, true); });
    sn.rawMethod("setBlendPos", 3, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.setBlendPos: name is required");
        if (args.size() < 2 || ev::isUndefined(args[1]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.setBlendPos: x is required");
        requireSkinnedMesh(unwrapSceneNode(self), "setBlendPos");
        std::string name = ev::toUtf8(args[0]);
        double px = 0.0, py = 0.0;
        if (hostIsArray(args[1])) {
            const ev::Persistent arr(args[1]);
            Value e0 = ev::getElement(arr.get(), 0);
            Value e1 = ev::getElement(arr.get(), 1);
            px = ev::isUndefined(e0) ? 0.0 : ev::toDouble(e0);
            py = ev::isUndefined(e1) ? 0.0 : ev::toDouble(e1);
        } else {
            px = ev::toDouble(args[1]);
            py = (args.size() >= 3 && !ev::isUndefined(args[2])) ? ev::toDouble(args[2]) : 0.0;
        }
        if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)); sm && sm->player()) {
            sm->player()->setBlendPos(name, static_cast<float>(px), static_cast<float>(py));
        }
        return self;
    });
    sn.rawMethod("blendState", 0, nodeBlendState);
    sn.rawMethod("playLayer", 3, nodePlayLayer);
    sn.rawMethod("stopLayer", 2, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.stopLayer: layer is required");
        requireSkinnedMesh(unwrapSceneNode(self), "stopLayer");
        int32_t layer = satCast<int32_t>(ev::toDouble(args[0]));
        float ft = 0.0f;
        if (args.size() >= 2) {
            if (ev::isNumber(args[1])) ft = static_cast<float>(ev::toDouble(args[1]));
            else if (ev::isObject(args[1])) {
                const ev::Persistent o(args[1]);
                Value fv = ev::getProperty(o.get(), "fadeTime");
                if (ev::isNumber(fv)) ft = static_cast<float>(ev::toDouble(fv));
            }
        }
        if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)); sm && sm->player()) {
            sm->player()->stopLayer(layer, ft);
        }
        return self;
    });
    sn.rawMethod("setLayerWeight", 2, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.setLayerWeight: layer is required");
        if (args.size() < 2 || ev::isUndefined(args[1]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.setLayerWeight: weight is required");
        requireSkinnedMesh(unwrapSceneNode(self), "setLayerWeight");
        int32_t layer = satCast<int32_t>(ev::toDouble(args[0]));
        float w = static_cast<float>(ev::toDouble(args[1]));
        if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)); sm && sm->player()) {
            if (!sm->player()->setLayerWeight(layer, w))
                return ev::throwTypeError("setLayerWeight: failed (empty or invalid slot)");
        }
        return self;
    });
    sn.rawMethod("addStateMachine", 1, nodeAddStateMachine);
    sn.rawMethod("travel", 1, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.travel: targetState is required");
        auto* sm = skinnedMeshOf(unwrapSceneNode(self));
        if (!sm) return ev::throwTypeError("travel: node is not a SkinnedMeshNode");
        if (!sm->player() || !sm->player()->hasStateMachine())
            return ev::throwTypeError("travel before addStateMachine throws");
        std::string target = ev::toUtf8(args[0]);
        if (target.empty()) return ev::throwTypeError("travel: target state required");
        if (!sm->player()->travel(target))
            return ev::throwTypeError("travel: unknown state '" + target + "'");
        return self;
    });
    sn.rawMethod("setRootMotion", 1, nodeSetRootMotion);
    sn.rawMethod("consumeRootMotion", 0, [](Value self, std::span<const Value>) -> Value {
        scene::AnimationPlayer::RootMotionDelta rm;
        if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)); sm && sm->player()) {
            rm = sm->player()->consumeRootMotion();
        }
        ev::Persistent t(makeSceneNumArray({rm.translation[0], rm.translation[1], rm.translation[2]}));
        ev::ObjectBuilder b;
        b.set("translation", t.get());
        b.set("yaw", ev::fromDouble(rm.yaw));
        return b.get();
    });
    sn.rawMethod("play", 2, nodePlay);
    sn.rawMethod("stop", 1, nodeStop);
    sn.rawMethod("pause", 0, [](Value self, std::span<const Value>) -> Value {
        setNodePausedState(unwrapSceneNode(self), true);
        return self;
    });
    sn.rawMethod("resume", 0, [](Value self, std::span<const Value>) -> Value {
        setNodePausedState(unwrapSceneNode(self), false);
        return self;
    });
    sn.rawMethod("setSkinningMatrices", 1, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.setSkinningMatrices: mats is required");
        auto* n = unwrapSceneNode(self);
        if (!n || n->type() != scene::SceneNode::Type::Mesh)
            return ev::throwTypeError("setSkinningMatrices: node is not a SkinnedMeshNode");
        auto* sm = static_cast<scene::MeshNode*>(n)->asSkinnedMesh();
        if (!sm) return ev::throwTypeError("setSkinningMatrices on plain mesh throws");
        std::vector<float> mats;
        if (!readFloatVector(args[0], mats) || mats.empty() || (mats.size() % 16 != 0))
            return ev::throwTypeError("setSkinningMatrices: expected Float32Array of 4x4 matrices");
        const double glide = args.size() > 1 && ev::isNumber(args[1]) ? ev::toDouble(args[1]) : 0.0;
        return ev::fromDouble(sm->setSkinningMatrices(mats.data(), mats.size() / 16,
                                                      glide > 0.0 ? (float)glide : 0.0f));
    });

    sn.rawProp("boneCount", [](Value self, std::span<const Value>) -> Value {
        auto* sm = skinnedMeshOf(unwrapSceneNode(self));
        return ev::fromDouble(sm ? sm->boneCount() : 0);
    });
    sn.rawProp("skinReady", [](Value self, std::span<const Value>) -> Value {
        auto* sm = skinnedMeshOf(unwrapSceneNode(self));
        return ev::fromBool(sm ? sm->skinReady() : false);
    });
    sn.rawProp("isPlaying", [](Value self, std::span<const Value>) -> Value {
        return ev::fromBool(getNodePlayingState(unwrapSceneNode(self)));
    });
    sn.rawProp("paused",
        [](Value self, std::span<const Value>) -> Value {
            return ev::fromBool(getNodePausedState(unwrapSceneNode(self)));
        },
        [](Value self, std::span<const Value> args) -> Value {
            setNodePausedState(unwrapSceneNode(self), !args.empty() && ev::toBool(args[0]));
            return ev::undefined();
        });
    sn.rawProp("currentAnimation", [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        std::string cur;
        if (n && n->type() == scene::SceneNode::Type::Sprite)
            cur = static_cast<scene::SpriteNode*>(n)->currentAnimation();
        else if (auto* sm = skinnedMeshOf(n); sm && sm->player())
            cur = sm->player()->currentClip();
        return cur.empty() ? ev::null() : ev::fromUtf8(cur);
    });
    sn.rawProp("animationDuration", [](Value self, std::span<const Value>) -> Value {
        auto* sm = skinnedMeshOf(unwrapSceneNode(self));
        return ev::fromDouble((sm && sm->player()) ? static_cast<double>(sm->player()->duration()) : 0.0);
    });
    sn.rawProp("animationTime",
        [](Value self, std::span<const Value>) -> Value {
            auto* sm = skinnedMeshOf(unwrapSceneNode(self));
            return ev::fromDouble((sm && sm->player()) ? static_cast<double>(sm->player()->time()) : 0.0);
        },
        [](Value self, std::span<const Value> args) -> Value {
            if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)); sm && sm->player() && !args.empty()) {
                sm->player()->setTime(static_cast<float>(ev::toDouble(args[0])));
            }
            return ev::undefined();
        });
    sn.rawProp("animationSpeed",
        [](Value self, std::span<const Value>) -> Value {
            auto* sm = skinnedMeshOf(unwrapSceneNode(self));
            return ev::fromDouble((sm && sm->player()) ? static_cast<double>(sm->player()->speed()) : 1.0);
        },
        [](Value self, std::span<const Value> args) -> Value {
            if (auto* sm = skinnedMeshOf(unwrapSceneNode(self)); sm && sm->player() && !args.empty()) {
                sm->player()->setSpeed(static_cast<float>(ev::toDouble(args[0])));
            }
            return ev::undefined();
        });
    sn.rawProp("state", [](Value self, std::span<const Value>) -> Value {
        auto* sm = skinnedMeshOf(unwrapSceneNode(self));
        if (!sm || !sm->player() || !sm->player()->hasStateMachine()) return ev::null();
        const auto& s = sm->player()->currentState();
        return s.empty() ? ev::null() : ev::fromUtf8(s);
    });

    sn.rawProp("onAnimationFinished",
        [](Value self, std::span<const Value>) -> Value {
            return getCallbackProp(self, "_onAnimationFinished");
        },
        [](Value self, std::span<const Value> args) -> Value {
            Value cb = args.empty() ? ev::undefined() : args[0];
            storeCallbackProp(self, "_onAnimationFinished", cb);
            if (auto* sm = skinnedMeshOf(unwrapSceneNode(self))) {
                if (ev::isFunction(cb)) {
                    auto fnRef = std::make_shared<ev::Persistent>(cb);
                    sm->ensurePlayer().setOnFinished([fnRef](const std::string& name) {
                        if (fnRef && ev::isFunction(fnRef->get())) {
                            ev::Persistent nameVal(ev::fromUtf8(name));
                            Value arg = nameVal.get();
                            ev::call(fnRef->get(), ev::undefined(), std::span<const Value>(&arg, 1));
                        }
                    });
                } else if (sm->player()) {
                    sm->player()->setOnFinished(nullptr);
                }
            }
            return ev::undefined();
        });
    sn.rawProp("onStateChanged",
        [](Value self, std::span<const Value>) -> Value {
            return getCallbackProp(self, "_onStateChanged");
        },
        [](Value self, std::span<const Value> args) -> Value {
            Value cb = args.empty() ? ev::undefined() : args[0];
            storeCallbackProp(self, "_onStateChanged", cb);
            if (auto* sm = skinnedMeshOf(unwrapSceneNode(self))) {
                if (ev::isFunction(cb)) {
                    auto fnRef = std::make_shared<ev::Persistent>(cb);
                    sm->ensurePlayer().setOnStateChanged([fnRef](const std::string& from, const std::string& to) {
                        if (fnRef && ev::isFunction(fnRef->get())) {
                            ev::Persistent fromVal(from.empty() ? ev::null() : ev::fromUtf8(from));
                            ev::Persistent toVal(ev::fromUtf8(to));
                            const Value argv[2] = {fromVal.get(), toVal.get()};
                            ev::call(fnRef->get(), ev::undefined(), std::span<const Value>(argv, 2));
                        }
                    });
                } else if (sm->player()) {
                    sm->player()->setOnStateChanged(nullptr);
                }
            }
            return ev::undefined();
        });
    sn.rawProp("onAnimationEnd",
        [](Value self, std::span<const Value>) -> Value {
            return getCallbackProp(self, "_onAnimationEnd");
        },
        [](Value self, std::span<const Value> args) -> Value {
            Value cb = args.empty() ? ev::undefined() : args[0];
            storeCallbackProp(self, "_onAnimationEnd", cb);
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Sprite) {
                auto* sp = static_cast<scene::SpriteNode*>(n);
                if (ev::isFunction(cb)) {
                    auto fnRef = std::make_shared<ev::Persistent>(cb);
                    sp->setOnAnimationEnd([fnRef](const std::string& clipName) {
                        if (fnRef && ev::isFunction(fnRef->get())) {
                            ev::Persistent arg(ev::fromUtf8(clipName));
                            Value a = arg.get();
                            ev::call(fnRef->get(), ev::undefined(), std::span<const Value>(&a, 1));
                        }
                    });
                } else {
                    sp->setOnAnimationEnd(nullptr);
                }
            }
            return ev::undefined();
        });
}

}  // namespace bro::bronze_host
