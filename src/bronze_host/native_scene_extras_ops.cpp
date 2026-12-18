// native_scene_extras_ops.cpp — InstancedMesh scatter/tube/LOD ops and applySceneNodeExtras.

#include "bronze_host/native_scene_extras_helpers.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_rooted.h"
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
namespace {

using namespace scene_extras;

bool meshDataOfValue(Value meshValIn, bromesh::MeshData& out, const char* who) {
    const Rooted meshVal(meshValIn);
    if (!ev::isObject(meshVal)) {
        ev::throwTypeError(std::string(who) + ": expected a Mesh or { positions, indices, ... }");
        return false;
    }
    if (const auto* md = bromesh::api::meshDataOf(meshVal)) {
        out = *md;
        return true;
    }
    if (!readFloatVector(ev::getProperty(meshVal, "positions"), out.positions) ||
        !readU32Vector(ev::getProperty(meshVal, "indices"), out.indices)) {
        ev::throwTypeError(std::string(who) + ": positions (Float32Array) and indices (Uint32Array) are required");
        return false;
    }
    readFloatVector(ev::getProperty(meshVal, "normals"), out.normals);
    readFloatVector(ev::getProperty(meshVal, "uvs"), out.uvs);
    readFloatVector(ev::getProperty(meshVal, "colors"), out.colors);
    readFloatVector(ev::getProperty(meshVal, "tangents"), out.tangents);
    readFloatVector(ev::getProperty(meshVal, "vegetation"), out.vegetation);
    if (out.normals.empty() && !out.positions.empty()) bromesh::computeNormals(out);
    return true;
}

bool readBoundsMinMax(Value o, float bmin[3], float bmax[3]) {
    const Rooted mn(ev::getProperty(o, "boundsMin"));
    const Rooted mx(ev::getProperty(o, "boundsMax"));
    std::vector<float> mnV, mxV;
    if (readSceneFloats(mn, mnV) && mnV.size() >= 3 && readSceneFloats(mx, mxV) && mxV.size() >= 3) {
        for (int i = 0; i < 3; ++i) {
            bmin[i] = mnV[i];
            bmax[i] = mxV[i];
        }
        return true;
    }
    return false;
}

void applyScatterImpl(scene::InstancedMeshNode* im, Value oIn) {
    const Rooted o(oIn);
    std::vector<float> seg, instSeg, veg;
    readSceneFloats(ev::getProperty(o, "segments"), seg);
    readSceneFloats(ev::getProperty(o, "instSeg"), instSeg);
    if (Value vegV = ev::getProperty(o, "vegetation"); ev::toBool(vegV)) {
        readSceneFloats(vegV, veg);
    }

    const size_t segCount = seg.size() / 8;
    if (segCount > 0 && !instSeg.empty()) {
        static constexpr const char* kKeys[] = {
            "seed", "upBias", "tiltJitter", "rollJitter", "baseScale",
            "scaleJitter", "scaleByRadius", "maxRadius", "densityFalloff",
            "clumps", "shell",
        };
        static constexpr double kDefaults[] = {0, 0.5, 0.3, 0.2, 1.0, 0.2, 0.0, 0.05, 0.0, 0, 0.4};
        double params[11];
        for (size_t i = 0; i < 11; ++i) {
            Value v = ev::getProperty(o, kKeys[i]);
            if (ev::isNumber(v)) params[i] = ev::toDouble(v);
            else if (ev::isBool(v)) params[i] = ev::toBool(v) ? 1.0 : 0.0;
            else params[i] = kDefaults[i];
        }
        scene::InstancedMeshNode::ScatterParams p;
        p.seed           = static_cast<uint32_t>(params[0]);
        p.upBias         = static_cast<float>(params[1]);
        p.tiltJitter     = static_cast<float>(params[2]);
        p.rollJitter     = static_cast<float>(params[3]);
        p.baseScale      = static_cast<float>(params[4]);
        p.scaleJitter    = static_cast<float>(params[5]);
        p.scaleByRadius  = static_cast<float>(params[6]);
        p.refRadius      = static_cast<float>(params[7]);
        p.densityFalloff = static_cast<float>(params[8]);
        p.clumps         = params[9] != 0.0;
        p.shell          = static_cast<float>(params[10]);

        float bmin[3], bmax[3];
        if (!readBoundsMinMax(o, bmin, bmax)) {
            bmin[0] = bmin[1] = bmin[2] = 1e30f;
            bmax[0] = bmax[1] = bmax[2] = -1e30f;
            for (size_t s = 0; s < segCount; ++s) {
                const float* r = seg.data() + s * 8;
                const float from[3] = {r[0], r[1], r[2]};
                const float to[3] = {r[0] + r[4], r[1] + r[5], r[2] + r[6]};
                for (int i = 0; i < 3; ++i) {
                    bmin[i] = std::min({bmin[i], from[i], to[i]});
                    bmax[i] = std::max({bmax[i], from[i], to[i]});
                }
            }
            const float pad = p.baseScale * (1.0f + p.scaleJitter) * 0.3f;
            for (int i = 0; i < 3; ++i) {
                bmin[i] -= pad;
                bmax[i] += pad;
            }
        }
        im->setScatterSegments(seg.data(), segCount, instSeg.data(), static_cast<uint32_t>(instSeg.size()),
                               p, bmin, bmax);
    }
    im->setVegetation(veg.data(), static_cast<uint32_t>(veg.size()));
}

void applyTubeImpl(scene::InstancedMeshNode* im, Value oIn) {
    const Rooted o(oIn);
    Value sidesV = ev::getProperty(o, "sides");
    int32_t sides = ev::isNumber(sidesV) ? satCast<int32_t>(ev::toDouble(sidesV)) : 6;
    if (sides < 3) sides = 6;
    Value rsV = ev::getProperty(o, "radiusScale");
    double radiusScale = ev::isNumber(rsV) ? ev::toDouble(rsV) : 1.0;
    const float rs = static_cast<float>(radiusScale > 0.0 ? radiusScale : 1.0);

    std::vector<float> seg, tangents, veg;
    readSceneFloats(ev::getProperty(o, "segments"), seg);
    if (Value tanV = ev::getProperty(o, "tangents"); ev::toBool(tanV)) {
        readSceneFloats(tanV, tangents);
    }
    if (Value vegV = ev::getProperty(o, "vegetation"); ev::toBool(vegV)) {
        readSceneFloats(vegV, veg);
    }

    const size_t segCount = seg.size() / 8;
    if (segCount > 0) {
        float bmin[3], bmax[3];
        if (!readBoundsMinMax(o, bmin, bmax)) {
            bmin[0] = bmin[1] = bmin[2] = 1e30f;
            bmax[0] = bmax[1] = bmax[2] = -1e30f;
            float maxR = 0.0f;
            for (size_t s = 0; s < segCount; ++s) {
                const float* r = seg.data() + s * 8;
                const float from[3] = {r[0], r[1], r[2]};
                const float to[3] = {r[4], r[5], r[6]};
                maxR = std::max({maxR, r[3], r[7]});
                for (int i = 0; i < 3; ++i) {
                    bmin[i] = std::min({bmin[i], from[i], to[i]});
                    bmax[i] = std::max({bmax[i], from[i], to[i]});
                }
            }
            const float pad = maxR * rs;
            for (int i = 0; i < 3; ++i) {
                bmin[i] -= pad;
                bmax[i] += pad;
            }
        }
        im->setTubeSegments(seg.data(), segCount, sides, rs, bmin, bmax,
                            tangents.size() >= segCount * 6 ? tangents.data() : nullptr);
    }
    im->setVegetation(veg.data(), static_cast<uint32_t>(veg.size()));
}

void destroyAndRethrow(Value nodeVal, Value thrown) {
    if (auto* cell = unwrapSceneNodeCell(nodeVal)) {
        if (auto* g = cell->graph(); auto* n = cell->node()) {
            if (g && n) g->destroyNode(n);
        }
    }
    ev::throwValue(thrown);
}

Value callMethodChecked(Value nodeVal, const char* name, std::span<const Value> args) {
    const Rooted nodeR(nodeVal);
    Value fn = ev::getProperty(nodeR, name);
    ev::CallResult res = ev::call(fn, nodeR, args);
    if (res.thrown) destroyAndRethrow(nodeR, res.value);
    return res.value;
}


}  // namespace

namespace scene_extras {
void installSceneExtraOps(ev::ClassBinding<HostSceneNodeCell>& sn) {
    // ---- Methods ----------------------------------------------------------
    sn.rawMethod("setAlphaCutoff", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* n = unwrapSceneNode(self);
        float v = static_cast<float>(toNum(arg0(a)));
        if (auto* m = meshOf(n)) m->setAlphaCutoff(v);
        else if (auto* im = instancedOf(n)) im->setAlphaCutoff(v);
        return self;
    });
    sn.rawMethod("setDoubleSided", 1, [](Value self, std::span<const Value> a) -> Value {
        if (auto* im = instancedOf(unwrapSceneNode(self))) im->setDoubleSided(ev::toBool(arg0(a)));
        return self;
    });
    sn.rawMethod("updateInstance", 2, [](Value self, std::span<const Value> a) -> Value {
        if (a.size() < 2 || ev::isUndefined(a[0]) || ev::isUndefined(a[1])) {
            return ev::throwTypeError("updateInstance: (index, 16 floats) are required");
        }
        auto* im = instancedOf(unwrapSceneNode(self));
        if (!im) return ev::throwTypeError("updateInstance: node is not an InstancedMesh");
        int32_t index = satCast<int32_t>(toNum(a[0]));
        std::vector<float> data;
        readSceneFloats(a[1], data);
        if (index < 0 || data.size() < 16) {
            return ev::throwTypeError("updateInstance: expected (index >= 0, 16 floats)");
        }
        im->updateInstance(static_cast<size_t>(index), data.data());
        return ev::undefined();
    });
    sn.rawMethod("updateInstances", 1, [](Value self, std::span<const Value> a) -> Value {
        if (auto* im = instancedOf(unwrapSceneNode(self))) {
            std::vector<float> data;
            if (!a.empty()) readSceneFloats(a[0], data);
            if (!data.empty() && data.size() % 16 != 0 && data.size() % 9 == 0) {
                im->setInstancesFromPosQuatScale(data.data(), data.size() / 9);
            } else {
                static float none = 0.0f;
                im->setInstances(data.empty() ? &none : data.data(), data.size() / 16);
            }
        }
        return self;
    });
    sn.rawMethod("setInstancedMesh", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0]) || ev::isNull(a[0])) {
            return ev::throwTypeError("setInstancedMesh: mesh is required");
        }
        auto* im = instancedOf(unwrapSceneNode(self));
        if (!im) return ev::throwTypeError("setInstancedMesh: node is not an InstancedMesh");
        bromesh::MeshData md;
        if (meshDataOfValue(a[0], md, "setInstancedMesh")) im->setMesh(std::move(md));
        return ev::undefined();
    });
    sn.rawMethod("setAtlasGrid", 2, [](Value self, std::span<const Value> a) -> Value {
        if (auto* im = instancedOf(unwrapSceneNode(self))) {
            int32_t cols = !a.empty() ? satCast<int32_t>(toNum(a[0])) : 0;
            int32_t rows = a.size() >= 2 ? satCast<int32_t>(toNum(a[1])) : 0;
            im->setAtlasGrid(cols, rows);
        }
        return ev::undefined();
    });
    sn.rawMethod("setScatterSegments", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isObject(a[0])) {
            return ev::throwTypeError("setScatterSegments: expected { segments, instSeg, ... }");
        }
        const Rooted o(a[0]);
        auto* im = instancedOf(unwrapSceneNode(self));
        if (!im) return ev::throwTypeError("setScatterSegments: node is not an InstancedMesh");
        applyScatterImpl(im, o);
        return ev::undefined();
    });
    sn.rawMethod("setTubeSegments", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isObject(a[0])) {
            return ev::throwTypeError("setTubeSegments: expected { segments, ... }");
        }
        const Rooted o(a[0]);
        auto* im = instancedOf(unwrapSceneNode(self));
        if (!im) return ev::throwTypeError("setTubeSegments: node is not an InstancedMesh");
        applyTubeImpl(im, o);
        return ev::undefined();
    });
    sn.rawMethod("setVegetation", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* im = instancedOf(unwrapSceneNode(self));
        if (!im) return ev::throwTypeError("setVegetation: node is not an InstancedMesh");
        std::vector<float> veg;
        if (!a.empty() && ev::toBool(a[0])) readSceneFloats(a[0], veg);
        im->setVegetation(veg.data(), static_cast<uint32_t>(veg.size()));
        return ev::undefined();
    });
}
}  // namespace scene_extras

using namespace scene_extras;
Value applySceneNodeExtras(Value nodeValIn, Value optsIn) {
    if (!ev::isObject(nodeValIn) || !ev::isObject(optsIn)) return nodeValIn;
    const Rooted nodeVal(nodeValIn);
    const Rooted opts(optsIn);
    auto* n = unwrapSceneNode(nodeVal);
    if (!n) return nodeVal.get();

    auto* m = meshOf(n);
    auto* im = instancedOf(n);
    auto* sh = shapeOf(n);
    auto* sp = spriteOf(n);
    auto* html = htmlOf(n);

    if (Value v = ev::getProperty(opts, "emissiveColor"); !ev::isUndefined(v)) setEmissiveColorValue(n, v);
    if (Value v = ev::getProperty(opts, "alphaCutoff"); !ev::isUndefined(v)) {
        float f = static_cast<float>(toNum(v));
        if (m) m->setAlphaCutoff(f);
        else if (im) im->setAlphaCutoff(f);
    }
    if (Value v = ev::getProperty(opts, "doubleSided"); !ev::isUndefined(v) && im) {
        im->setDoubleSided(ev::toBool(v));
    }
    if (Value v = ev::getProperty(opts, "thinPixels"); !ev::isUndefined(v) && im) {
        im->setThinPixels(static_cast<float>(toNum(v)));
    }
    if (Value v = ev::getProperty(opts, "nearClipDist"); !ev::isUndefined(v)) {
        float f = static_cast<float>(toNum(v));
        if (m) m->setNearClipDist(f);
        else if (im) im->setNearClipDist(f);
    }
    if (Value v = ev::getProperty(opts, "fadeOutDist"); !ev::isUndefined(v)) {
        float f = static_cast<float>(toNum(v));
        if (m) m->setFadeOutDist(f);
        else if (im) im->setFadeOutDist(f);
    }
    if (Value v = ev::getProperty(opts, "fadeInDist"); !ev::isUndefined(v)) {
        float f = static_cast<float>(toNum(v));
        if (m) m->setFadeInDist(f);
        else if (im) im->setFadeInDist(f);
    }
    if (Value v = ev::getProperty(opts, "billboard"); !ev::isUndefined(v)) setBillboardValue(n, v);

    if (sh) {
        if (Value v = ev::getProperty(opts, "radius"); !ev::isUndefined(v)) sh->setRadius(static_cast<float>(toNum(v)));
        if (Value v = ev::getProperty(opts, "fillColor"); !ev::isUndefined(v)) {
            bromath::Color c;
            if (colorOf(toStr(v).c_str(), c)) sh->setFillColor(c);
        }
        if (Value v = ev::getProperty(opts, "strokeColor"); !ev::isUndefined(v)) {
            bromath::Color c;
            if (colorOf(toStr(v).c_str(), c)) sh->setStrokeColor(c);
        }
        if (Value v = ev::getProperty(opts, "strokeWidth"); !ev::isUndefined(v)) {
            double w = toNum(v);
            sh->setStrokeWidth(static_cast<float>(w));
            if (w <= 0.0) sh->setHasStroke(false);
        }
    }
    if (sp) {
        if (Value v = ev::getProperty(opts, "frameIndex"); !ev::isUndefined(v)) {
            sp->setFrameIndex(satCast<int32_t>(toNum(v)));
        }
    }
    if (html) {
        if (Value v = ev::getProperty(opts, "pxPerUnit"); !ev::isUndefined(v)) {
            double d = toNum(v);
            if (d > 0.0) html->setPxPerUnit(static_cast<float>(d));
        }
        if (Value v = ev::getProperty(opts, "worldAnchor"); !ev::isUndefined(v)) {
            std::vector<double> wa;
            if (!ev::toBool(v)) html->clearWorldAnchor();
            else if (readSceneDoubles(v, wa) && wa.size() >= 3) {
                html->setWorldAnchor({static_cast<float>(wa[0]), static_cast<float>(wa[1]), static_cast<float>(wa[2])});
            }
        }
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) html->setName(ev::toUtf8(v));
        Value axV = ev::getProperty(opts, "anchorX"), ayV = ev::getProperty(opts, "anchorY");
        if (!ev::isUndefined(axV) || !ev::isUndefined(ayV))
            html->setAnchor(ev::isUndefined(axV) ? 0.5f : static_cast<float>(toNum(axV)),
                            ev::isUndefined(ayV) ? 0.5f : static_cast<float>(toNum(ayV)));
        std::vector<double> off;
        if (Value v = ev::getProperty(opts, "offset"); !ev::isUndefined(v) && readSceneDoubles(v, off) && off.size() >= 2)
            html->setOffset(static_cast<float>(off[0]), static_cast<float>(off[1]));
        if (Value v = ev::getProperty(opts, "opacity"); !ev::isUndefined(v)) html->setOpacity(static_cast<float>(toNum(v)));
    }
    if (im) {
        if (Value atlasV = ev::getProperty(opts, "atlas"); ev::isObject(atlasV)) {
            const Rooted atlas(atlasV);
            Value colsV = ev::getProperty(atlas, "cols");
            if (ev::isUndefined(colsV)) colsV = ev::getProperty(atlas, "columns");
            Value rowsV = ev::getProperty(atlas, "rows");
            if (!ev::isUndefined(colsV) && !ev::isUndefined(rowsV)) {
                im->setAtlasGrid(satCast<int32_t>(toNum(colsV)), satCast<int32_t>(toNum(rowsV)));
            }
        }
        if (Value v = ev::getProperty(opts, "scatter"); ev::isObject(v)) applyScatterImpl(im, v);
        if (Value v = ev::getProperty(opts, "tube"); ev::isObject(v)) applyTubeImpl(im, v);
        if (Value v = ev::getProperty(opts, "vegetation"); ev::toBool(v)) {
            std::vector<float> veg;
            readSceneFloats(v, veg);
            im->setVegetation(veg.data(), static_cast<uint32_t>(veg.size()));
        }
    }
    if (m || im) {
        if (Value modV = ev::getProperty(opts, "module"); ev::isString(modV)) {
            const Rooted modR(modV);
            const Rooted fileR(ev::getProperty(opts, "file"));
            const Rooted modsR(ev::getProperty(opts, "modules"));
            const Rooted knobsR(ev::getProperty(opts, "knobs"));
            Value shaderArgs[4] = {modR, fileR, modsR, knobsR};
            callMethodChecked(nodeVal, "setShaderModule", shaderArgs);

            if (Value unifV = ev::getProperty(opts, "uniforms"); ev::toBool(unifV)) {
                const Rooted uniformsR(unifV);
                const Rooted objCtor(ev::globalValue("Object").value);
                const Rooted keysFn(ev::getProperty(objCtor, "keys"));
                Value arg = uniformsR;
                ev::CallResult keysRes = ev::call(keysFn, objCtor, std::span<const Value>(&arg, 1));
                if (keysRes.thrown) destroyAndRethrow(nodeVal, keysRes.value);
                const Rooted keysArr(keysRes.value);
                Value lenV = ev::getProperty(keysArr, "length");
                const int32_t len = ev::isNumber(lenV) ? std::max(0, satCast<int32_t>(ev::toDouble(lenV))) : 0;
                for (int32_t i = 0; i < len; ++i) {
                    const Rooted kR(ev::getElement(keysArr, static_cast<uint32_t>(i)));
                    const std::string key = ev::toUtf8(kR);
                    const Rooted valR(ev::getProperty(uniformsR, key));
                    Value uArgs[2] = {kR, valR};
                    callMethodChecked(nodeVal, "setShaderUniform", uArgs);
                }
            }
        }
    }
    return nodeVal.get();
}

}  // namespace bro::bronze_host
