// native_scene_lods.cpp — Per-LOD mesh and specialized .bk shader bindings for
// InstancedMeshNode (node.setLodMeshes / createInstancedMesh({ lods })).

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/host_values.h"

#include <bromesh/api.h>
#include <bromesh/manipulation/normals.h>
#include <bromesh/primitives/primitives.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {
namespace {

float lodOptFloat(Value obj, const char* key, float def) {
    Value v = ev::getProperty(obj, key);
    return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
}

Value lodObjectKeys(Value obj) {
    const ev::Persistent o(obj);
    const ev::Persistent objCtor(ev::globalValue("Object").value);
    Value keysFn = ev::getProperty(objCtor.get(), "keys");
    const Value arg = o.get();
    ev::CallResult res = ev::call(keysFn, objCtor.get(), std::span<const Value>(&arg, 1));
    return res.thrown ? makeEmptyArray() : res.value;
}

bool readLodKnobs(Value knobsObj, std::vector<std::pair<std::string, double>>& out, std::string& err) {
    if (ev::isNull(knobsObj) || !ev::isObject(knobsObj)) {
        err = "setLodMeshes: knobs must map names to numbers or booleans";
        return false;
    }
    const ev::Persistent ko(knobsObj);
    const ev::Persistent keysArr(lodObjectKeys(ko.get()));
    const uint32_t klen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
    for (uint32_t i = 0; i < klen; ++i) {
        std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
        Value v = ev::getProperty(ko.get(), k);
        double val = 0.0;
        if (ev::isNumber(v)) val = ev::toDouble(v);
        else if (ev::isBool(v)) val = ev::toBool(v) ? 1.0 : 0.0;
        else {
            err = "setLodMeshes: knob '" + k + "' must be a number or boolean";
            return false;
        }
        bool replaced = false;
        for (auto& ex : out) {
            if (ex.first == k) {
                ex.second = val;
                replaced = true;
                break;
            }
        }
        if (!replaced) out.emplace_back(std::move(k), val);
    }
    return true;
}

bool readLodMesh(Value item, bromesh::MeshData& out, std::string& err) {
    const Rooted meshV(ev::getProperty(item, "mesh"));
    if (ev::isString(meshV)) {
        const std::string type = ev::toUtf8(meshV);
        auto cnt = [&](const char* k, float def) -> int {
            return std::clamp(satCast<int>(lodOptFloat(item, k, def)), 3, 4096);
        };
        auto halfH = [&]() -> float {
            Value hh = ev::getProperty(item, "halfHeight");
            if (ev::isNumber(hh)) return static_cast<float>(ev::toDouble(hh));
            Value h = ev::getProperty(item, "height");
            return ev::isNumber(h) ? static_cast<float>(ev::toDouble(h)) * 0.5f : 0.5f;
        };
        if (type == "sphere") {
            out = bromesh::sphere(lodOptFloat(item, "radius", 0.5f), cnt("segments", 16), cnt("rings", 12));
        } else if (type == "cylinder") {
            out = bromesh::cylinder(lodOptFloat(item, "radius", 0.5f), halfH(), cnt("segments", 16));
        } else if (type == "capsule") {
            out = bromesh::capsule(lodOptFloat(item, "radius", 0.5f), halfH(), cnt("segments", 16), cnt("rings", 8));
        } else if (type == "plane") {
            out = bromesh::plane(lodOptFloat(item, "halfW", 5.0f), lodOptFloat(item, "halfD", 5.0f),
                                 std::clamp(satCast<int>(lodOptFloat(item, "subdivX", 1)), 1, 4096),
                                 std::clamp(satCast<int>(lodOptFloat(item, "subdivZ", 1)), 1, 4096));
        } else if (type == "torus") {
            out = bromesh::torus(lodOptFloat(item, "majorRadius", 1.0f), lodOptFloat(item, "minorRadius", 0.3f),
                                 cnt("majorSegments", static_cast<float>(cnt("segments", 24))), cnt("minorSegments", 12));
        } else {
            out = bromesh::box(lodOptFloat(item, "halfW", 0.5f), lodOptFloat(item, "halfH", 0.5f),
                               lodOptFloat(item, "halfD", 0.5f));
        }
    } else if (ev::isObject(meshV)) {
        if (const auto* md = bromesh::api::meshDataOf(meshV)) {
            out = *md;
        } else {
            readFloatVector(ev::getProperty(meshV, "positions"), out.positions);
            readU32Vector(ev::getProperty(meshV, "indices"), out.indices);
            readFloatVector(ev::getProperty(meshV, "normals"), out.normals);
            readFloatVector(ev::getProperty(meshV, "uvs"), out.uvs);
            readFloatVector(ev::getProperty(meshV, "colors"), out.colors);
            readFloatVector(ev::getProperty(meshV, "tangents"), out.tangents);
        }
    } else {
        err = "setLodMeshes: each LOD entry requires a 'mesh' (Mesh, primitive name, or { positions, indices })";
        return false;
    }
    if (out.empty()) {
        err = "setLodMeshes: LOD mesh is empty";
        return false;
    }
    if (out.normals.empty() && !out.positions.empty()) bromesh::computeNormals(out);
    return true;
}

bool readLodShader(scene::SceneGraph* g, const scene::InstancedMeshNode* node, Value item,
                   std::unique_ptr<scene::CustomShaderState>& outState, std::string& err) {
    const Rooted shaderV(ev::getProperty(item, "shader"));
    const Rooted knobsV(ev::getProperty(item, "knobs"));
    const bool hasShader = !ev::isUndefined(shaderV) && !ev::isNull(shaderV);
    const bool hasKnobs = !ev::isUndefined(knobsV) && !ev::isNull(knobsV);
    if (!hasShader && !hasKnobs) return true;

    std::string source;
    std::string file = "hook.bk";
    std::vector<std::pair<std::string, std::string>> modules;
    std::vector<std::pair<std::string, double>> knobs;
    std::vector<scene::CustomShaderUniform> baseUniforms;
    Rooted uniformsObj(ev::undefined());

    if (hasShader) {
        if (ev::isString(shaderV)) {
            source = ev::toUtf8(shaderV);
        } else if (ev::isObject(shaderV)) {
            Value modV = ev::getProperty(shaderV, "module");
            if (!ev::isString(modV)) {
                err = "setLodMeshes: LOD shader.module must be a string";
                return false;
            }
            source = ev::toUtf8(modV);
            Value fV = ev::getProperty(shaderV, "file");
            if (ev::isString(fV)) file = ev::toUtf8(fV);
            Value mV = ev::getProperty(shaderV, "modules");
            if (!ev::isUndefined(mV) && !ev::isNull(mV)) {
                if (!ev::isObject(mV)) {
                    err = "setLodMeshes: LOD shader.modules must map names to strings";
                    return false;
                }
                const ev::Persistent mp(mV);
                const ev::Persistent keysArr(lodObjectKeys(mp.get()));
                const uint32_t mlen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
                for (uint32_t i = 0; i < mlen; ++i) {
                    std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
                    Value sv = ev::getProperty(mp.get(), k);
                    if (!ev::isString(sv)) {
                        err = "setLodMeshes: LOD module '" + k + "' must be a string";
                        return false;
                    }
                    modules.emplace_back(std::move(k), ev::toUtf8(sv));
                }
            }
            Value skV = ev::getProperty(shaderV, "knobs");
            if (!ev::isUndefined(skV) && !ev::isNull(skV)) {
                if (!readLodKnobs(skV, knobs, err)) return false;
            }
            uniformsObj.set(ev::getProperty(shaderV, "uniforms"));
        } else {
            err = "setLodMeshes: LOD shader must be a source string or { module, file?, modules?, knobs?, uniforms? }";
            return false;
        }
        if (source.empty()) {
            err = "setLodMeshes: LOD shader source is empty";
            return false;
        }
        if (const scene::CustomShaderState* base = node->customShader()) baseUniforms = base->uniforms;
    } else {
        const scene::CustomShaderState* base = node->customShader();
        if (!base || !base->isModule()) {
            err = "setLodMeshes: LOD knobs require a node shader module or per-LOD shader";
            return false;
        }
        source = base->module;
        file = base->moduleFile.empty() ? "hook.bk" : base->moduleFile;
        modules = base->modules;
        knobs = base->knobs;
        baseUniforms = base->uniforms;
    }

    if (hasKnobs) {
        if (!readLodKnobs(knobsV, knobs, err)) return false;
    }

    bool hasVertex = false;
    std::string compErr;
    if (!g->compileShaderModule(scene::SceneRenderer::CustomShaderTarget::Instanced, source, file, modules, hasVertex,
                                compErr, knobs)) {
        err = compErr.empty() ? "setLodMeshes: LOD shader compilation failed" : compErr;
        return false;
    }

    auto st = scene::CustomShaderState::makeModule(std::move(source), std::move(file), std::move(modules),
                                                   std::move(knobs));
    if (hasVertex) {
        st->hasVertex = true;
        st->hasVertexPos = true;
    }
    st->uniforms = std::move(baseUniforms);

    if (!ev::isUndefined(uniformsObj) && !ev::isNull(uniformsObj) && ev::isObject(uniformsObj)) {
        const ev::Persistent keysArr(lodObjectKeys(uniformsObj));
        const uint32_t ulen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
        for (uint32_t i = 0; i < ulen; ++i) {
            std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
            Value uv = ev::getProperty(uniformsObj, k);
            std::vector<double> vals;
            if (ev::isNumber(uv)) vals.push_back(ev::toDouble(uv));
            else readSceneDoubles(uv, vals);
            if (!vals.empty()) {
                float fvals[4] = {0, 0, 0, 0};
                const int comps = std::clamp(static_cast<int>(vals.size()), 1, 4);
                for (int c = 0; c < comps; ++c) fvals[c] = static_cast<float>(vals[static_cast<size_t>(c)]);
                st->setUniform(k, comps, fvals);
            }
        }
    }
    outState = std::move(st);
    return true;
}

}  // namespace

Value applyInstancedLodMeshes(Value self, Value lodsVal, bool* outFailed) {
    auto failType = [&](const std::string& msg) -> Value {
        if (outFailed) *outFailed = true;
        return ev::throwTypeError(msg);
    };
    auto failErr = [&](const std::string& msg) -> Value {
        if (outFailed) *outFailed = true;
        return ev::throwError(msg);
    };
    auto* cell = unwrapSceneNodeCell(self);
    auto* n = cell ? cell->node() : nullptr;
    auto* g = cell ? cell->graph() : nullptr;
    if (!n || !g || n->type() != scene::SceneNode::Type::InstancedMesh) return self;
    auto* im = static_cast<scene::InstancedMeshNode*>(n);

    if (ev::isUndefined(lodsVal) || ev::isNull(lodsVal)) {
        im->clearLodMeshes();
        return self;
    }
    if (!ev::isObject(lodsVal)) {
        return failType("setLodMeshes: expected an array of LOD descriptors");
    }
    const ev::Persistent arr(lodsVal);
    Value lenV = ev::getProperty(arr.get(), "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) {
        return failType("setLodMeshes: expected an array of LOD descriptors");
    }
    if (len == 0) {
        im->clearLodMeshes();
        return self;
    }

    std::vector<scene::InstancedMeshNode::LodLevel> levels;
    levels.reserve(len);
    float prevMax = 0.0f;
    for (uint32_t i = 0; i < len; ++i) {
        Value item = ev::getElement(arr.get(), i);
        if (!ev::isObject(item)) {
            return failType("setLodMeshes: each LOD entry must be an object");
        }
        const Rooted itemR(item);
        scene::InstancedMeshNode::LodLevel lvl;
        std::string err;
        if (!readLodMesh(itemR, lvl.mesh, err)) return failType(err);

        Value minV = ev::getProperty(itemR, "minDistance");
        if (ev::isUndefined(minV)) minV = ev::getProperty(itemR, "minDist");
        double minD = ev::isNumber(minV) ? ev::toDouble(minV) : static_cast<double>(prevMax);
        if (!(minD >= 0.0) || !std::isfinite(minD)) minD = 0.0;
        lvl.minDistance = static_cast<float>(minD);

        Value maxV = ev::getProperty(itemR, "maxDistance");
        if (ev::isUndefined(maxV)) maxV = ev::getProperty(itemR, "maxDist");
        if (ev::isUndefined(maxV)) maxV = ev::getProperty(itemR, "distance");
        if (ev::isNumber(maxV)) {
            const double d = ev::toDouble(maxV);
            lvl.maxDistance = (std::isfinite(d) && d > 0.0) ? static_cast<float>(d) : 0.0f;
        } else {
            lvl.maxDistance = 0.0f;
        }
        prevMax = lvl.maxDistance;

        Value fadeV = ev::getProperty(itemR, "fade");
        if (ev::isNumber(fadeV)) {
            const double f = ev::toDouble(fadeV);
            lvl.fade = std::clamp(static_cast<float>(std::isfinite(f) ? f : 0.0), 0.0f, 1.0f);
        }
        Value castV = ev::getProperty(itemR, "castsShadow");
        if (!ev::isUndefined(castV)) lvl.castsShadow = ev::toBool(castV);
        Value shOnlyV = ev::getProperty(itemR, "shadowOnly");
        if (!ev::isUndefined(shOnlyV)) lvl.shadowOnly = ev::toBool(shOnlyV);

        if (!readLodShader(g, im, itemR, lvl.customShader, err)) {
            return failErr(err);
        }
        levels.push_back(std::move(lvl));
    }

    im->setLodMeshes(std::move(levels));
    return self;
}

}  // namespace bro::bronze_host
