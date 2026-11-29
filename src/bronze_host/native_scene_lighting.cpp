// native_scene_lighting.cpp — LightNode, ShapeNode, SpriteNode, HtmlNode,
// ParticleNode, Particles3DNode, GaussianSplatNode, DecalNode, and
// ReflectionProbeNode directly bound onto `bro.lighting`.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_bro_namespaces.h"
#include "scene/nodes/light_node.h"
#include "scene/nodes/shape_node.h"
#include "scene/nodes/sprite_node.h"
#include "scene/nodes/html_node.h"
#include "scene/nodes/particle_node.h"
#include "scene/nodes/particles3d_node.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/decal_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "util/asset_path.h"
#include <broimage/decode.h>
#include <bromesh/io/splat_ply.h>
#include <unordered_map>

namespace bro::bronze_host {
namespace {

std::unordered_map<scene::DecalNode*, std::string> s_decalTextures;

template <typename T>
T* typedNode(Value self, scene::SceneNode::Type expected) {
    if (!ev::isObject(self)) return nullptr;
    auto* n = nodeOf(ev::handleData(self));
    return (n && n->type() == expected) ? static_cast<T*>(n) : nullptr;
}

template <typename T>
bool readNumbers(Value v, size_t minCount, size_t maxCount, T* out) {
    auto ta = ev::typedArrayInfo(v);
    if (ta.data) {
        if (ta.elementCount < minCount) return false;
        const size_t n = std::min<size_t>(ta.elementCount, maxCount);
        if (ta.elementKind == ev::elements::Float64) {
            const auto* p = reinterpret_cast<const double*>(ta.data);
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<T>(p[i]);
            return true;
        }
        if (ta.elementKind == ev::elements::Float32) {
            const auto* p = reinterpret_cast<const float*>(ta.data);
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<T>(p[i]);
            return true;
        }
        if (ta.elementKind == ev::elements::Int32) {
            const auto* p = reinterpret_cast<const int32_t*>(ta.data);
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<T>(p[i]);
            return true;
        }
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const size_t len = static_cast<size_t>(std::max(0, satCast<int32_t>(ev::toDouble(lenV))));
    if (len < minCount) return false;
    const size_t n = std::min(len, maxCount);
    for (size_t i = 0; i < n; ++i) out[i] = static_cast<T>(ev::toDouble(ev::getElement(arr.get(), static_cast<uint32_t>(i))));
    return true;
}

Value makeNumArray(std::initializer_list<double> vals) {
    ev::ArrayBuilder ab;
    for (double x : vals) ab.push(ev::fromDouble(x));
    return ab.get();
}

template <typename Decorate>
void mountNodeClass(ev::Persistent& ns, const char* className, Decorate&& decorate) {
    std::string msg = std::string("bro.lighting.") + className +
                      " is not constructible: instances come from the natives that return one";
    const ev::Persistent ctor(ev::makeFunction(
        [msg](Value, std::span<const Value>) -> Value { return ev::throwTypeError(msg); }, 0, className));
    {
        ev::ObjectBuilder proto(ev::getProperty(ctor.get(), "prototype"));
        if (ev::isObject(proto.get())) {
            proto.set("constructor", ctor.get());
            decorate(proto);
        }
    }
    ns.set(ev::setProperty(ns.get(), className, ctor.get()));
}

Value lightColorGet(Value self, std::span<const Value>) {
    if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light)) {
        auto c = l->color();
        return makeNumArray({c.x, c.y, c.z});
    }
    return makeNumArray({1.0, 1.0, 1.0});
}

Value lightColorSet(Value self, std::span<const Value> args) {
    float c[3]{};
    if (!args.empty() && readNumbers(args[0], 3, 3, c)) {
        if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light)) {
            l->setColor(c[0], c[1], c[2]);
        }
    }
    return ev::undefined();
}

Value shapeColorGet(Value self, std::span<const Value>) {
    if (auto* s = typedNode<scene::ShapeNode>(self, scene::SceneNode::Type::Shape)) {
        auto c = s->fillColor();
        return makeNumArray({c.r, c.g, c.b, c.a});
    }
    return makeNumArray({1.0, 1.0, 1.0, 1.0});
}

Value shapeColorSet(Value self, std::span<const Value> args) {
    if (args.empty()) return ev::undefined();
    float c[4] = {0.f, 0.f, 0.f, 1.f};
    if (!readNumbers(args[0], 3, 4, c)) return ev::undefined();
    if (auto* s = typedNode<scene::ShapeNode>(self, scene::SceneNode::Type::Shape)) {
        s->setFillColor(bromath::Color{c[0], c[1], c[2], c[3]});
    }
    return ev::undefined();
}

Value shapeTypeGet(Value self, std::span<const Value>) {
    auto* s = typedNode<scene::ShapeNode>(self, scene::SceneNode::Type::Shape);
    if (!s) return ev::fromUtf8("rect");
    switch (s->shape()) {
        case scene::ShapeNode::Shape::Rect: return ev::fromUtf8("rect");
        case scene::ShapeNode::Shape::RoundRect: return ev::fromUtf8("roundRect");
        case scene::ShapeNode::Shape::Circle: return ev::fromUtf8("circle");
        case scene::ShapeNode::Shape::Ellipse: return ev::fromUtf8("ellipse");
        case scene::ShapeNode::Shape::Polygon: return ev::fromUtf8("polygon");
        case scene::ShapeNode::Shape::Line: return ev::fromUtf8("line");
    }
    return ev::fromUtf8("rect");
}

Value shapeTypeSet(Value self, std::span<const Value> args) {
    if (args.empty() || !ev::isString(args[0])) return ev::undefined();
    auto* s = typedNode<scene::ShapeNode>(self, scene::SceneNode::Type::Shape);
    if (!s) return ev::undefined();
    const std::string v = ev::toUtf8(args[0]);
    if (v == "rect") s->setShape(scene::ShapeNode::Shape::Rect);
    else if (v == "roundRect") s->setShape(scene::ShapeNode::Shape::RoundRect);
    else if (v == "circle") s->setShape(scene::ShapeNode::Shape::Circle);
    else if (v == "ellipse") s->setShape(scene::ShapeNode::Shape::Ellipse);
    else if (v == "polygon") s->setShape(scene::ShapeNode::Shape::Polygon);
    else if (v == "line") s->setShape(scene::ShapeNode::Shape::Line);
    return ev::undefined();
}

Value decalTextureGet(Value self, std::span<const Value>) {
    auto* dn = typedNode<scene::DecalNode>(self, scene::SceneNode::Type::Decal);
    if (!dn) return ev::fromUtf8("");
    auto it = s_decalTextures.find(dn);
    return ev::fromUtf8(it != s_decalTextures.end() ? it->second : std::string{});
}

Value decalTextureSet(Value self, std::span<const Value> args) {
    if (args.empty() || !ev::isString(args[0])) return ev::undefined();
    auto* dn = typedNode<scene::DecalNode>(self, scene::SceneNode::Type::Decal);
    if (!dn) return ev::undefined();
    std::string v = ev::toUtf8(args[0]);
    s_decalTextures[dn] = v;
    broimage::Image img;
    if (broimage::decode_file(readableAssetPath(v), img) && img.width > 0 && img.height > 0) {
        dn->setAlbedoTexture(img.width, img.height, img.pixels.data());
    }
    return ev::undefined();
}

}  // namespace

void installLightingApi(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "lighting"));

    mountNodeClass(ns, "LightNode", [](ev::ObjectBuilder& proto) {
        proto.accessor("color", lightColorGet, lightColorSet);
        proto.accessor("intensity",
            [](Value self, std::span<const Value>) -> Value {
                auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light);
                return ev::fromDouble(l ? l->intensity() : 1.0);
            },
            [](Value self, std::span<const Value> a) -> Value {
                if (!a.empty()) if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light))
                    l->setIntensity(static_cast<float>(ev::toDouble(a[0])));
                return ev::undefined();
            });
        proto.accessor("range",
            [](Value self, std::span<const Value>) -> Value {
                auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light);
                return ev::fromDouble(l ? l->range() : 10.0);
            },
            [](Value self, std::span<const Value> a) -> Value {
                if (!a.empty()) if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light))
                    l->setRange(static_cast<float>(ev::toDouble(a[0])));
                return ev::undefined();
            });
        proto.accessor("innerCone",
            [](Value self, std::span<const Value>) -> Value {
                auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light);
                return ev::fromDouble(l ? l->innerAngle() : 0.0);
            },
            [](Value self, std::span<const Value> a) -> Value {
                if (!a.empty()) if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light))
                    l->setInnerAngle(static_cast<float>(ev::toDouble(a[0])));
                return ev::undefined();
            });
        proto.accessor("outerCone",
            [](Value self, std::span<const Value>) -> Value {
                auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light);
                return ev::fromDouble(l ? l->outerAngle() : 0.0);
            },
            [](Value self, std::span<const Value> a) -> Value {
                if (!a.empty()) if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light))
                    l->setOuterAngle(static_cast<float>(ev::toDouble(a[0])));
                return ev::undefined();
            });
        proto.accessor("castShadow",
            [](Value self, std::span<const Value>) -> Value {
                auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light);
                return ev::fromBool(l ? l->castsShadow() : false);
            },
            [](Value self, std::span<const Value> a) -> Value {
                if (!a.empty()) if (auto* l = typedNode<scene::LightNode>(self, scene::SceneNode::Type::Light))
                    l->setCastsShadow(ev::toBool(a[0]));
                return ev::undefined();
            });
    });

    mountNodeClass(ns, "ShapeNode", [](ev::ObjectBuilder& proto) {
        proto.accessor("shapeType", shapeTypeGet, shapeTypeSet);
        proto.accessor("color", shapeColorGet, shapeColorSet);
        proto.accessor("size",
            [](Value self, std::span<const Value>) -> Value {
                auto* s = typedNode<scene::ShapeNode>(self, scene::SceneNode::Type::Shape);
                return s ? makeNumArray({s->width(), s->height()}) : makeNumArray({0.0, 0.0});
            },
            [](Value self, std::span<const Value> a) -> Value {
                float sz[2]{};
                if (!a.empty() && readNumbers(a[0], 2, 2, sz)) {
                    if (auto* s = typedNode<scene::ShapeNode>(self, scene::SceneNode::Type::Shape))
                        s->setSize(sz[0], sz[1]);
                }
                return ev::undefined();
            });
    });

    mountNodeClass(ns, "SpriteNode", [](ev::ObjectBuilder& proto) {
        proto.accessor("texture",
            [](Value self, std::span<const Value>) -> Value {
                auto* s = typedNode<scene::SpriteNode>(self, scene::SceneNode::Type::Sprite);
                return ev::fromUtf8(s ? s->imagePath() : std::string{});
            },
            [](Value self, std::span<const Value> a) -> Value {
                if (!a.empty() && ev::isString(a[0])) {
                    if (auto* s = typedNode<scene::SpriteNode>(self, scene::SceneNode::Type::Sprite))
                        s->setImagePath(readableAssetPath(ev::toUtf8(a[0])));
                }
                return ev::undefined();
            });
        proto.accessor("size",
            [](Value self, std::span<const Value>) -> Value {
                auto* s = typedNode<scene::SpriteNode>(self, scene::SceneNode::Type::Sprite);
                return s ? makeNumArray({s->width(), s->height()}) : makeNumArray({0.0, 0.0});
            },
            [](Value self, std::span<const Value> a) -> Value {
                float sz[2]{};
                if (!a.empty() && readNumbers(a[0], 2, 2, sz)) {
                    if (auto* s = typedNode<scene::SpriteNode>(self, scene::SceneNode::Type::Sprite))
                        s->setSize(sz[0], sz[1]);
                }
                return ev::undefined();
            });
        proto.def("addAnimation", 2, [](Value self, std::span<const Value>) -> Value { return self; });
        proto.def("play", 1, [](Value self, std::span<const Value> a) -> Value {
            if (a.empty() || ev::isUndefined(a[0]))
                return ev::throwTypeError("bro.lighting.SpriteNode.prototype.play: name is required");
            if (auto* s = typedNode<scene::SpriteNode>(self, scene::SceneNode::Type::Sprite)) {
                std::string name = ev::toUtf8(a[0]);
                if (!name.empty()) s->play(name);
                else s->resume();
            }
            return ev::undefined();
        });
        proto.def("stop", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* s = typedNode<scene::SpriteNode>(self, scene::SceneNode::Type::Sprite)) s->stop();
            return ev::undefined();
        });
    });

    mountNodeClass(ns, "HtmlNode", [](ev::ObjectBuilder& proto) {
        proto.def("setHtml", 1, [](Value self, std::span<const Value> a) -> Value {
            if (a.empty() || ev::isUndefined(a[0]))
                return ev::throwTypeError("bro.lighting.HtmlNode.prototype.setHtml: html is required");
            if (auto* h = typedNode<scene::HtmlNode>(self, scene::SceneNode::Type::Html))
                h->setHtml(ev::toUtf8(a[0]));
            return ev::undefined();
        });
        proto.def("markHtmlDirty", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* h = typedNode<scene::HtmlNode>(self, scene::SceneNode::Type::Html)) h->markDirty();
            return ev::undefined();
        });
    });

    mountNodeClass(ns, "ParticleNode", [](ev::ObjectBuilder& proto) {
        proto.def("burst", 1, [](Value self, std::span<const Value> a) -> Value {
            if (a.empty() || ev::isUndefined(a[0]))
                return ev::throwTypeError("bro.lighting.ParticleNode.prototype.burst: count is required");
            if (auto* p = typedNode<scene::ParticleNode>(self, scene::SceneNode::Type::Particles))
                p->burst(satCast<int32_t>(ev::toDouble(a[0])));
            return ev::undefined();
        });
        proto.def("clear", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* p = typedNode<scene::ParticleNode>(self, scene::SceneNode::Type::Particles)) p->clear();
            return ev::undefined();
        });
    });

    mountNodeClass(ns, "Particles3DNode", [](ev::ObjectBuilder& proto) {
        proto.def("burst", 1, [](Value self, std::span<const Value> a) -> Value {
            if (a.empty() || ev::isUndefined(a[0]))
                return ev::throwTypeError("bro.lighting.Particles3DNode.prototype.burst: count is required");
            if (auto* p = typedNode<scene::Particles3DNode>(self, scene::SceneNode::Type::Particles3D))
                p->burst(satCast<int32_t>(ev::toDouble(a[0])));
            return ev::undefined();
        });
        proto.def("clear", 0, [](Value self, std::span<const Value>) -> Value {
            if (auto* p = typedNode<scene::Particles3DNode>(self, scene::SceneNode::Type::Particles3D)) p->clear();
            return ev::undefined();
        });
    });

    mountNodeClass(ns, "GaussianSplatNode", [](ev::ObjectBuilder& proto) {
        proto.def("savePly", 1, [](Value self, std::span<const Value> a) -> Value {
            if (a.empty() || ev::isUndefined(a[0]))
                return ev::throwTypeError("bro.lighting.GaussianSplatNode.prototype.savePly: path is required");
            if (auto* sn = typedNode<scene::GaussianSplatNode>(self, scene::SceneNode::Type::GaussianSplat)) {
                const std::string out = bro::util::resolveAssetPath(ev::toUtf8(a[0]));
                requirePathAccess(out, true);  // the host's gate (host_access.h)
                bromesh::saveSplatPLY(sn->cloud(), out);
            }
            return ev::undefined();
        });
    });

    mountNodeClass(ns, "DecalNode", [](ev::ObjectBuilder& proto) {
        proto.accessor("texture", decalTextureGet, decalTextureSet);
        proto.accessor("size",
            [](Value self, std::span<const Value>) -> Value {
                auto* dn = typedNode<scene::DecalNode>(self, scene::SceneNode::Type::Decal);
                if (!dn) return makeNumArray({1.0, 1.0, 1.0});
                auto sc = dn->scale();
                return makeNumArray({sc.x, sc.y, sc.z});
            },
            [](Value self, std::span<const Value> a) -> Value {
                float sz[3]{};
                if (!a.empty() && readNumbers(a[0], 3, 3, sz)) {
                    if (auto* dn = typedNode<scene::DecalNode>(self, scene::SceneNode::Type::Decal))
                        dn->setScale(sz[0], sz[1], sz[2]);
                }
                return ev::undefined();
            });
    });

    mountNodeClass(ns, "ReflectionProbeNode", [](ev::ObjectBuilder& proto) {
        auto cap = [](Value self, std::span<const Value>) -> Value {
            if (auto* rp = typedNode<scene::ReflectionProbeNode>(self, scene::SceneNode::Type::ReflectionProbe))
                rp->requestCapture();
            return ev::undefined();
        };
        proto.def("probeCapture", 0, cap);
        proto.def("capture", 0, cap);
    });
}

}  // namespace bro::bronze_host
