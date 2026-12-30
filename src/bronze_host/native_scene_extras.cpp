// native_scene_extras.cpp — SceneNode per-type accessors (alphaCutoff,
// doubleSided, interior, priority, emissiveColor, radius, fillColor /
// strokeColor / strokeWidth, billboard, nearClipDist, fadeOutDist, fadeInDist,
// frameIndex, anchorX/Y, cornerRadius, pxPerUnit, staticBatch, atlasCols/Rows,
// isScatter, isTube), instanced-mesh methods, and applySceneNodeExtras.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/native_scene_extras_helpers.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/host_values.h"
#include "util/string_utils.h"

#include <bromesh/api.h>
#include <bromesh/manipulation/normals.h>
#include <bromesh/mesh_data.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace canvas = bro::canvas;

using namespace scene_extras;

void installSceneExtraMethods(ev::ClassBinding<HostSceneNodeCell>& sn) {
    // ---- alphaCutoff (Mesh, InstancedMesh) --------------------------------
    sn.rawProp("alphaCutoff",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) return ev::fromDouble(m->alphaCutoff());
            if (auto* im = instancedOf(n)) return ev::fromDouble(im->alphaCutoff());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) m->setAlphaCutoff(static_cast<float>(toNum(arg0(a))));
            else if (auto* im = instancedOf(n)) im->setAlphaCutoff(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });

    // ---- doubleSided --------------------------------------
    sn.rawProp("doubleSided",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) return ev::fromBool(m->twoSided());
            auto* im = instancedOf(n);
            return im ? ev::fromBool(im->doubleSided()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) m->setTwoSided(ev::toBool(arg0(a)));
            else if (auto* im = instancedOf(n)) im->setDoubleSided(ev::toBool(arg0(a)));
            return ev::undefined();
        });

    sn.rawProp("thinPixels",
        [](Value self, std::span<const Value>) -> Value {
            auto* im = instancedOf(unwrapSceneNode(self));
            return im ? ev::fromDouble(im->thinPixels()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* im = instancedOf(unwrapSceneNode(self))) im->setThinPixels(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });

    // ---- clears (Mesh, InstancedMesh) --------------------------------------
    sn.rawProp("clears",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) return ev::fromBool(m->clears());
            if (auto* im = instancedOf(n)) return ev::fromBool(im->clears());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            const bool on = ev::toBool(arg0(a));
            if (auto* m = meshOf(n)) m->setClears(on);
            else if (auto* im = instancedOf(n)) im->setClears(on);
            return ev::undefined();
        });

    // ---- nearClipDist / fadeOutDist / fadeInDist (Mesh, InstancedMesh) ----
    sn.rawProp("nearClipDist",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) return ev::fromDouble(m->nearClipDist());
            if (auto* im = instancedOf(n)) return ev::fromDouble(im->nearClipDist());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) m->setNearClipDist(static_cast<float>(toNum(arg0(a))));
            else if (auto* im = instancedOf(n)) im->setNearClipDist(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("fadeOutDist",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) return ev::fromDouble(m->fadeOutDist());
            if (auto* im = instancedOf(n)) return ev::fromDouble(im->fadeOutDist());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) m->setFadeOutDist(static_cast<float>(toNum(arg0(a))));
            else if (auto* im = instancedOf(n)) im->setFadeOutDist(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("fadeInDist",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) return ev::fromDouble(m->fadeInDist());
            if (auto* im = instancedOf(n)) return ev::fromDouble(im->fadeInDist());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* m = meshOf(n)) m->setFadeInDist(static_cast<float>(toNum(arg0(a))));
            else if (auto* im = instancedOf(n)) im->setFadeInDist(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });

    // ---- emissiveColor (Mesh, InstancedMesh) ------------------------------
    sn.rawProp("emissiveColor",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            const float* c = nullptr;
            if (auto* m = meshOf(n)) c = m->emissiveColor();
            else if (auto* im = instancedOf(n)) c = im->emissiveColor();
            return c ? makeSceneNumArray({c[0], c[1], c[2]}) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            setEmissiveColorValue(unwrapSceneNode(self), arg0(a));
            return ev::undefined();
        });

    // ---- interior (ReflectionProbe) / priority (Probe, InteriorVolume) ----
    sn.rawProp("interior",
        [](Value self, std::span<const Value>) -> Value {
            auto* p = probeOf(unwrapSceneNode(self));
            return p ? ev::fromDouble(p->interior()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* p = probeOf(unwrapSceneNode(self))) p->setInterior(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("priority",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* p = probeOf(n)) return ev::fromDouble(p->priority());
            if (auto* iv = interiorVolumeOf(n)) return ev::fromDouble(iv->priority());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            int32_t v = satCast<int32_t>(toNum(arg0(a)));
            if (auto* p = probeOf(n)) p->setPriority(v);
            else if (auto* iv = interiorVolumeOf(n)) iv->setPriority(v);
            return ev::undefined();
        });

    // ---- InteriorVolume properties ----------------------------------------
    sn.rawProp("skyVisibility",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromDouble(iv->skyVisibility()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setSkyVisibility(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("sunVisibility",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromDouble(iv->sunVisibility()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setSunVisibility(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("ambientColor",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            if (!iv) return ev::undefined();
            const auto& c = iv->ambientColor();
            return makeSceneNumArray({c.x, c.y, c.z});
        },
        [](Value self, std::span<const Value> a) -> Value {
            setAmbientColorValue(interiorVolumeOf(unwrapSceneNode(self)), arg0(a));
            return ev::undefined();
        });
    sn.rawProp("ambientIntensity",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromDouble(iv->ambientIntensity()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setAmbientIntensity(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("blendDistance",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromDouble(iv->blendDistance()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setBlendDistance(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("windowDepth",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromDouble(iv->windowDepth()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setWindowDepth(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("shape",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            if (!iv) return ev::undefined();
            switch (iv->shape()) {
                case scene::InteriorVolumeNode::Shape::Cylinder: return ev::fromUtf8("cylinder");
                case scene::InteriorVolumeNode::Shape::Ellipsoid: return ev::fromUtf8("ellipsoid");
                default: return ev::fromUtf8("box");
            }
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            if (!iv || a.empty() || !ev::isString(a[0])) return ev::undefined();
            const std::string sh = ev::toUtf8(a[0]);
            if (sh == "cylinder") iv->setShape(scene::InteriorVolumeNode::Shape::Cylinder);
            else if (sh == "ellipsoid" || sh == "sphere") iv->setShape(scene::InteriorVolumeNode::Shape::Ellipsoid);
            else iv->setShape(scene::InteriorVolumeNode::Shape::Box);
            return ev::undefined();
        });
    sn.rawProp("localUp",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            if (!iv) return ev::undefined();
            const auto& u = iv->localUp();
            return makeSceneNumArray({u.x, u.y, u.z});
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            if (!iv || a.empty()) return ev::undefined();
            std::vector<double> v;
            if (readSceneDoubles(a[0], v) && v.size() >= 3 &&
                std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])) {
                iv->setLocalUp({static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])});
            }
            return ev::undefined();
        });
    sn.rawProp("windowShare",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromDouble(iv->windowShare()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setWindowShare(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("affectExposure",
        [](Value self, std::span<const Value>) -> Value {
            auto* iv = interiorVolumeOf(unwrapSceneNode(self));
            return iv ? ev::fromBool(iv->affectExposure()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* iv = interiorVolumeOf(unwrapSceneNode(self))) iv->setAffectExposure(ev::toBool(arg0(a)));
            return ev::undefined();
        });

    // ---- Shape: radius, fillColor, strokeColor, strokeWidth, cornerRadius -
    // (`radius` is a light's too: its size, which its shadows' penumbra is
    // as wide as.)
    sn.rawProp("radius",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Light)
                return ev::fromDouble(static_cast<scene::LightNode*>(n)->radius());
            auto* s = shapeOf(n);
            return s ? ev::fromDouble(s->radius()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Light)
                static_cast<scene::LightNode*>(n)->setRadius(static_cast<float>(toNum(arg0(a))));
            else if (auto* s = shapeOf(n)) s->setRadius(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("fillColor",
        [](Value self, std::span<const Value>) -> Value {
            auto* s = shapeOf(unwrapSceneNode(self));
            return s ? ev::fromUtf8(cssStringOf(s->fillColor())) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* s = shapeOf(unwrapSceneNode(self))) {
                bromath::Color c;
                if (colorOf(toStr(arg0(a)).c_str(), c)) s->setFillColor(c);
            }
            return ev::undefined();
        });
    sn.rawProp("strokeColor",
        [](Value self, std::span<const Value>) -> Value {
            auto* s = shapeOf(unwrapSceneNode(self));
            return s ? ev::fromUtf8(cssStringOf(s->strokeColor())) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* s = shapeOf(unwrapSceneNode(self))) {
                bromath::Color c;
                if (colorOf(toStr(arg0(a)).c_str(), c)) s->setStrokeColor(c);
            }
            return ev::undefined();
        });
    sn.rawProp("strokeWidth",
        [](Value self, std::span<const Value>) -> Value {
            auto* s = shapeOf(unwrapSceneNode(self));
            return s ? ev::fromDouble(s->strokeWidth()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* s = shapeOf(unwrapSceneNode(self))) {
                double v = toNum(arg0(a));
                s->setStrokeWidth(static_cast<float>(v));
                if (v <= 0.0) s->setHasStroke(false);
            }
            return ev::undefined();
        });
    sn.rawProp("cornerRadius",
        [](Value self, std::span<const Value>) -> Value {
            auto* s = shapeOf(unwrapSceneNode(self));
            return s ? ev::fromDouble(s->cornerRadius()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* s = shapeOf(unwrapSceneNode(self))) s->setCornerRadius(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });

    // ---- Sprite / Shape: frameIndex, anchorX, anchorY ---------------------
    sn.rawProp("frameIndex",
        [](Value self, std::span<const Value>) -> Value {
            auto* s = spriteOf(unwrapSceneNode(self));
            return s ? ev::fromDouble(s->frameIndex()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* s = spriteOf(unwrapSceneNode(self))) s->setFrameIndex(satCast<int32_t>(toNum(arg0(a))));
            return ev::undefined();
        });
    sn.rawProp("anchorX",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* s = shapeOf(n)) return ev::fromDouble(s->anchorX());
            if (auto* s = spriteOf(n)) return ev::fromDouble(s->anchorX());
            if (auto* h = htmlOf(n)) return ev::fromDouble(h->anchorX());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            float ax = static_cast<float>(toNum(arg0(a)));
            if (auto* s = shapeOf(n)) s->setAnchor(ax, s->anchorY());
            else if (auto* s = spriteOf(n)) s->setAnchor(ax, s->anchorY());
            else if (auto* h = htmlOf(n)) h->setAnchor(ax, h->anchorY());
            return ev::undefined();
        });
    sn.rawProp("anchorY",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (auto* s = shapeOf(n)) return ev::fromDouble(s->anchorY());
            if (auto* s = spriteOf(n)) return ev::fromDouble(s->anchorY());
            if (auto* h = htmlOf(n)) return ev::fromDouble(h->anchorY());
            return ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            auto* n = unwrapSceneNode(self);
            float ay = static_cast<float>(toNum(arg0(a)));
            if (auto* s = shapeOf(n)) s->setAnchor(s->anchorX(), ay);
            else if (auto* s = spriteOf(n)) s->setAnchor(s->anchorX(), ay);
            else if (auto* h = htmlOf(n)) h->setAnchor(h->anchorX(), ay);
            return ev::undefined();
        });

    // ---- Html: its subtree, screen placement --------------------------------
    sn.rawProp("root", [](Value self, std::span<const Value>) -> Value {
        auto* h = htmlOf(unwrapSceneNode(self));
        return h && h->root() ? hostElementValue(h->root()) : ev::undefined();
    });
    sn.rawProp("screen",
        [](Value self, std::span<const Value>) -> Value {
            auto* h = htmlOf(unwrapSceneNode(self));
            return h ? ev::fromBool(h->screen()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* h = htmlOf(unwrapSceneNode(self))) h->setScreen(ev::toBool(arg0(a)));
            return ev::undefined();
        });
    sn.rawProp("offset",
        [](Value self, std::span<const Value>) -> Value {
            auto* h = htmlOf(unwrapSceneNode(self));
            return h ? makeSceneNumArray({h->offsetX(), h->offsetY()}) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            std::vector<double> v;
            if (auto* h = htmlOf(unwrapSceneNode(self)); h && readSceneDoubles(arg0(a), v) && v.size() >= 2)
                h->setOffset(static_cast<float>(v[0]), static_cast<float>(v[1]));
            return ev::undefined();
        });
    sn.rawProp("opacity",
        [](Value self, std::span<const Value>) -> Value {
            auto* h = htmlOf(unwrapSceneNode(self));
            return h ? ev::fromDouble(h->opacity()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* h = htmlOf(unwrapSceneNode(self))) h->setOpacity(static_cast<float>(toNum(arg0(a))));
            return ev::undefined();
        });

    // ---- Html: pxPerUnit --------------------------------------------------
    sn.rawProp("pxPerUnit",
        [](Value self, std::span<const Value>) -> Value {
            auto* h = htmlOf(unwrapSceneNode(self));
            return h ? ev::fromDouble(h->pxPerUnit()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* h = htmlOf(unwrapSceneNode(self))) {
                double v = toNum(arg0(a));
                if (v > 0.0) h->setPxPerUnit(static_cast<float>(v));
            }
            return ev::undefined();
        });

    // ---- InstancedMesh: staticBatch, atlasCols, atlasRows, isScatter, isTube
    sn.rawProp("staticBatch",
        [](Value self, std::span<const Value>) -> Value {
            auto* im = instancedOf(unwrapSceneNode(self));
            return im ? ev::fromBool(im->staticBatch()) : ev::undefined();
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* im = instancedOf(unwrapSceneNode(self))) im->setStaticBatch(ev::toBool(arg0(a)));
            return ev::undefined();
        });
    sn.rawProp("atlasCols", [](Value self, std::span<const Value>) -> Value {
        auto* im = instancedOf(unwrapSceneNode(self));
        return ev::fromDouble(im ? im->atlasCols() : 0);
    });
    sn.rawProp("atlasRows", [](Value self, std::span<const Value>) -> Value {
        auto* im = instancedOf(unwrapSceneNode(self));
        return ev::fromDouble(im ? im->atlasRows() : 0);
    });
    sn.rawProp("isScatter", [](Value self, std::span<const Value>) -> Value {
        auto* im = instancedOf(unwrapSceneNode(self));
        return ev::fromBool(im && im->isScatter());
    });
    sn.rawProp("isTube", [](Value self, std::span<const Value>) -> Value {
        auto* im = instancedOf(unwrapSceneNode(self));
        return ev::fromBool(im && im->isTube());
    });

    // ---- billboard (all nodes) --------------------------------------------
    sn.rawProp("billboard",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::fromUtf8("");
            return ev::fromUtf8(n->billboardMode() == scene::SceneNode::BillboardMode::YLock ? "ylock" : "full");
        },
        [](Value self, std::span<const Value> a) -> Value {
            setBillboardValue(unwrapSceneNode(self), arg0(a));
            return ev::undefined();
        });

    scene_extras::installSceneExtraOps(sn);
}

}  // namespace bro::bronze_host
