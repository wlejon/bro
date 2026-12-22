// native_scene_particles.cpp — SceneGraph.createParticles: the 2D ParticleNode
// and its emitter options (docs/scene-nodes-api.js ParticleNodeOptions).

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_rooted.h"
#include "scene/nodes/particle_node.h"

#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

float optFloat(Value obj, const char* key, float def) {
    Value v = ev::getProperty(obj, key);
    return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
}

bool optColor(Value v, bromath::Color& out) {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    if (!parseColorValue(v, r, g, b, a)) return false;
    out = {r, g, b, a};
    return true;
}

// The emitter half of the options. maxParticles runs first (it reallocates the pool) and burst last.
void applyParticleOpts(scene::ParticleNode* node, Value optsIn) {
    const Rooted opts(optsIn);
    if (Value v = ev::getProperty(opts, "maxParticles"); ev::isNumber(v)) {
        node->setMaxParticles(satCast<int>(ev::toDouble(v)));
    }
    if (Value v = ev::getProperty(opts, "texture"); ev::isString(v)) {
        const std::string tex = ev::toUtf8(v);
        requirePathAccess(tex, false);
        node->setTexturePath(tex);
    }
    if (Value v = ev::getProperty(opts, "blend"); ev::isString(v)) {
        node->setBlend(ev::toUtf8(v) == "additive" ? scene::ParticleNode::Blend::Additive
                                                  : scene::ParticleNode::Blend::Normal);
    }
    if (Value v = ev::getProperty(opts, "rate"); ev::isNumber(v)) {
        node->setRate(static_cast<float>(ev::toDouble(v)));
    }
    if (Value v = ev::getProperty(opts, "lifetime"); ev::isNumber(v)) {
        float lt = static_cast<float>(ev::toDouble(v));
        node->setLifetime(lt, lt);
    } else if (ev::isObject(v)) {
        const Rooted r(v);
        node->setLifetime(optFloat(r, "min", 0.5f), optFloat(r, "max", 1.0f));
    }
    if (Value v = ev::getProperty(opts, "velocity"); ev::isObject(v)) {
        const Rooted r(v);
        node->setVelocity(optFloat(r, "angle", -90.0f), optFloat(r, "angleSpread", 360.0f),
                          optFloat(r, "speed", 100.0f), optFloat(r, "speedSpread", 0.0f));
    }
    if (Value v = ev::getProperty(opts, "gravity"); ev::isObject(v)) {
        const Rooted r(v);
        std::vector<float> g2;
        if (readSceneFloats(r, g2) && g2.size() >= 2) {
            node->setGravity(g2[0], g2[1]);
        } else {
            node->setGravity(optFloat(r, "x", 0.0f), optFloat(r, "y", 0.0f));
        }
    }
    if (Value v = ev::getProperty(opts, "size"); ev::isNumber(v)) {
        float sz = static_cast<float>(ev::toDouble(v));
        node->setSize(sz, sz);
    } else if (ev::isObject(v)) {
        const Rooted r(v);
        node->setSize(optFloat(r, "start", 6.0f), optFloat(r, "end", 0.0f));
    }
    if (Value v = ev::getProperty(opts, "color"); !ev::isUndefined(v)) {
        const Rooted cVal(v);
        bromath::Color start{1.0f, 1.0f, 1.0f, 1.0f};
        bool isListLike = ev::isString(cVal) || ev::isTypedArray(cVal) ||
                          (ev::isObject(cVal) && ev::isNumber(ev::getProperty(cVal, "length")));
        if (isListLike) {
            if (optColor(cVal, start)) {
                node->setColors(start, bromath::Color{start.r, start.g, start.b, 0.0f});
            }
        } else if (ev::isObject(cVal)) {
            optColor(ev::getProperty(cVal, "start"), start);
            bromath::Color end{start.r, start.g, start.b, 0.0f};  // fades out unless told otherwise
            optColor(ev::getProperty(cVal, "end"), end);
            node->setColors(start, end);
        }
    }
    if (Value v = ev::getProperty(opts, "rotation"); ev::isObject(v)) {
        const Rooted r(v);
        node->setRotation(optFloat(r, "start", 0.0f), optFloat(r, "spinSpeed", 0.0f),
                          optFloat(r, "spinSpread", 0.0f));
    }
    if (Value v = ev::getProperty(opts, "drag"); ev::isNumber(v)) {
        node->setDrag(static_cast<float>(ev::toDouble(v)));
    }

    Value ap = ev::getProperty(opts, "autoplay");
    if (ev::isBool(ap) && !ev::toBool(ap)) node->stop();
    else node->play();

    if (Value v = ev::getProperty(opts, "burst"); ev::isNumber(v)) {
        node->burst(satCast<int>(ev::toDouble(v)));
    }
}

Value createParticles(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();

    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    requireSceneOptions(opts, "createParticles");
    auto* node = g->createParticles();
    if (!node) return ev::undefined();
    g->root()->addChild(node);

    if (ev::isObject(opts)) {
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) {
            node->setName(ev::toUtf8(v));
        }
        Value posV = ev::getProperty(opts, "position");
        std::vector<float> pos;
        if (readSceneFloats(posV, pos) && pos.size() >= 2) {
            node->setPosition(pos[0], pos[1], pos.size() >= 3 ? pos[2] : 0.0f);
        } else {
            Value xv = ev::getProperty(opts, "x");
            Value yv = ev::getProperty(opts, "y");
            if (!ev::isUndefined(xv) || !ev::isUndefined(yv)) {
                node->setPosition(ev::isNumber(xv) ? static_cast<float>(ev::toDouble(xv)) : 0.0f,
                                  ev::isNumber(yv) ? static_cast<float>(ev::toDouble(yv)) : 0.0f, 0.0f);
            }
        }
        if (Value v = ev::getProperty(opts, "visible"); ev::isBool(v)) {
            node->setVisible(ev::toBool(v));
        }
        applyParticleOpts(node, opts);
    } else {
        node->play();
    }
    return wrapSceneNodeValue(node, g);
}

}  // namespace

void installSceneParticleMethods(ev::ClassBinding<HostSceneGraphCell>& sg,
                                 ev::ClassBinding<HostSceneNodeCell>& sn) {
    (void)sn;
    sg.rawMethod("createParticles", 1, createParticles);
}

}  // namespace bro::bronze_host
