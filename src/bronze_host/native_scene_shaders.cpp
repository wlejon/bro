// native_scene_shaders.cpp — Custom shader, uniform, buffer, texture, and
// instanced cull bindings on SceneNode.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include <brotensor/api.h>
#include "bronze_host/host_values.h"
#include "render/vulkan_compute.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {
namespace {

struct ParsedShaderArgs {
    std::string source;
    std::string file;
    std::vector<std::pair<std::string, std::string>> modules;
    std::vector<std::pair<std::string, double>> knobs;
    std::vector<std::pair<std::string, std::vector<double>>> uniforms;
};

Value makeJsError(const char* ctorName, const std::string& msg) {
    ev::Persistent msgVal(ev::fromUtf8(msg));
    auto g = ev::globalValue(ctorName);
    if (g.found) {
        Value arg = msgVal.get();
        ev::CallResult res = ev::construct(g.value, std::span<const Value>(&arg, 1));
        if (!res.thrown) return res.value;
    }
    return msgVal.get();
}

Value objectKeys(Value obj) {
    const ev::Persistent o(obj);
    const ev::Persistent objCtor(ev::globalValue("Object").value);
    Value keysFn = ev::getProperty(objCtor.get(), "keys");
    const Value arg = o.get();
    ev::CallResult res = ev::call(keysFn, objCtor.get(), std::span<const Value>(&arg, 1));
    return res.thrown ? makeEmptyArray() : res.value;
}

bool parseUniformNumericValue(Value val, std::vector<double>& out) {
    out.clear();
    if (ev::isNumber(val)) {
        out.push_back(ev::toDouble(val));
        return true;
    }
    if (auto ta = ev::typedArrayInfo(val); ta.data) {
        return readSceneDoubles(val, out);
    }
    if (hostIsArray(val)) {
        const ev::Persistent arr(val);
        Value lenV = ev::getProperty(arr.get(), "length");
        uint32_t len = 0;
        if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) return false;
        out.resize(len);
        for (uint32_t i = 0; i < len; ++i) {
            Value el = ev::getElement(arr.get(), i);
            if (!ev::isNumber(el)) return false;
            out[i] = ev::toDouble(el);
        }
        return true;
    }
    return false;
}

void applyShaderUniform(scene::SceneNode* n, const std::string& name, const std::vector<double>& vals) {
    if (!n || name.empty() || vals.empty()) return;
    float fvals[4] = {0, 0, 0, 0};
    int comps = std::clamp(static_cast<int>(vals.size()), 1, 4);
    for (int i = 0; i < comps; ++i) fvals[i] = static_cast<float>(vals[static_cast<size_t>(i)]);
    if (n->type() == scene::SceneNode::Type::Mesh) {
        static_cast<scene::MeshNode*>(n)->setCustomShaderUniform(name.c_str(), comps, fvals);
    } else if (n->type() == scene::SceneNode::Type::InstancedMesh) {
        static_cast<scene::InstancedMeshNode*>(n)->setCustomShaderUniform(name.c_str(), comps, fvals);
    }
}

bool parseShaderModuleArgs(std::span<const Value> args, ParsedShaderArgs& out, std::string& err) {
    ev::Persistent sourceV(args.size() > 0 ? args[0] : ev::undefined());
    ev::Persistent fileV(args.size() > 1 ? args[1] : ev::undefined());
    ev::Persistent modulesV(args.size() > 2 ? args[2] : ev::undefined());
    ev::Persistent knobsV(args.size() > 3 ? args[3] : ev::undefined());
    ev::Persistent uniformsV(ev::undefined());

    if (ev::isObject(sourceV.get())) {
        const ev::Persistent opts(sourceV.get());
        fileV.set(ev::getProperty(opts.get(), "file"));
        modulesV.set(ev::getProperty(opts.get(), "modules"));
        uniformsV.set(ev::getProperty(opts.get(), "uniforms"));
        knobsV.set(ev::getProperty(opts.get(), "knobs"));
        sourceV.set(ev::getProperty(opts.get(), "module"));
    } else if (ev::isObject(fileV.get())) {
        const ev::Persistent opts(fileV.get());
        fileV.set(ev::getProperty(opts.get(), "file"));
        modulesV.set(ev::getProperty(opts.get(), "modules"));
        uniformsV.set(ev::getProperty(opts.get(), "uniforms"));
        knobsV.set(ev::getProperty(opts.get(), "knobs"));
    }

    if (!ev::isString(sourceV.get())) {
        err = "setShaderModule expects the module's source";
        return false;
    }
    out.source = ev::toUtf8(sourceV.get());
    if (out.source.empty()) {
        err = "setShaderModule expects the module's source";
        return false;
    }

    if (!ev::isUndefined(fileV.get())) {
        if (!ev::isString(fileV.get())) {
            err = "file must be a string";
            return false;
        }
        out.file = ev::toUtf8(fileV.get());
    } else {
        out.file.clear();
    }

    const bool hasModules = !ev::isUndefined(modulesV.get());
    if (hasModules && (ev::isNull(modulesV.get()) || !ev::isObject(modulesV.get()))) {
        err = "modules must map names to sources";
        return false;
    }
    const bool hasKnobs = !ev::isUndefined(knobsV.get());
    if (hasKnobs && (ev::isNull(knobsV.get()) || !ev::isObject(knobsV.get()))) {
        err = "knobs must map names to numbers or booleans";
        return false;
    }

    out.uniforms.clear();
    if (!ev::isUndefined(uniformsV.get())) {
        if (ev::isNull(uniformsV.get()) || !ev::isObject(uniformsV.get())) {
            err = "uniforms must be an object";
            return false;
        }
        const ev::Persistent keysArr(objectKeys(uniformsV.get()));
        uint32_t klen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
        for (uint32_t i = 0; i < klen; ++i) {
            std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
            Value v = ev::getProperty(uniformsV.get(), k);
            std::vector<double> nums;
            if (!parseUniformNumericValue(v, nums)) {
                err = "Uniform values must be numeric";
                return false;
            }
            out.uniforms.emplace_back(std::move(k), std::move(nums));
        }
    }

    out.modules.clear();
    out.knobs.clear();
    if (hasModules) {
        const ev::Persistent keysArr(objectKeys(modulesV.get()));
        uint32_t klen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
        out.modules.reserve(klen);
        for (uint32_t i = 0; i < klen; ++i) {
            std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
            Value v = ev::getProperty(modulesV.get(), k);
            if (!ev::isString(v)) {
                err = "module '" + k + "' must be a string";
                return false;
            }
            out.modules.emplace_back(std::move(k), ev::toUtf8(v));
        }
    }
    if (hasKnobs) {
        const ev::Persistent keysArr(objectKeys(knobsV.get()));
        uint32_t klen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
        out.knobs.reserve(klen);
        for (uint32_t i = 0; i < klen; ++i) {
            std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
            Value v = ev::getProperty(knobsV.get(), k);
            if (ev::isNumber(v)) {
                out.knobs.emplace_back(std::move(k), ev::toDouble(v));
            } else if (ev::isBool(v)) {
                out.knobs.emplace_back(std::move(k), ev::toBool(v) ? 1.0 : 0.0);
            } else {
                err = "knob '" + k + "' must be a number or boolean";
                return false;
            }
        }
    }
    return true;
}

bool applyShaderModuleImpl(HostSceneNodeCell* cell, const ParsedShaderArgs& parsed, std::string& outErr) {
    auto* n = cell ? cell->node() : nullptr;
    auto* g = cell ? cell->graph() : nullptr;
    if (!n || !g) {
        outErr = "setShaderModule: node or scene destroyed";
        return false;
    }
    ShaderModuleArgs args;
    std::string err;
    if (!resolveShaderModuleTarget(n, args, err)) {
        outErr = "setShaderModule: " + err;
        return false;
    }
    args.source = parsed.source;
    args.file = parsed.file.empty() ? "hook.bk" : parsed.file;
    args.modules = parsed.modules;
    args.knobs = parsed.knobs;
    bool hasVertex = false;
    if (!g->compileShaderModule(args.target, args.source, args.file, args.modules, hasVertex, err, args.knobs)) {
        outErr = err.empty() ? "module compilation failed" : err;
        return false;
    }
    if (args.isSkinned) {
        bool staticVertex = false;
        std::string errStatic;
        g->compileShaderModule(scene::SceneRenderer::CustomShaderTarget::Static, args.source, args.file,
                               args.modules, staticVertex, errStatic, args.knobs);
    }
    if (n->type() == scene::SceneNode::Type::Mesh) {
        static_cast<scene::MeshNode*>(n)->setCustomShaderModule(
            args.source, args.file, std::move(args.modules), hasVertex, std::move(args.knobs));
    } else {
        static_cast<scene::InstancedMeshNode*>(n)->setCustomShaderModule(
            args.source, args.file, std::move(args.modules), hasVertex, std::move(args.knobs));
    }
    for (const auto& [k, v] : parsed.uniforms) {
        applyShaderUniform(n, k, v);
    }
    return true;
}

Value nodeSetShaderModule(Value self, std::span<const Value> args) {
    ParsedShaderArgs parsed;
    std::string err;
    if (!parseShaderModuleArgs(args, parsed, err)) {
        return ev::throwTypeError(err);
    }
    if (!applyShaderModuleImpl(unwrapSceneNodeCell(self), parsed, err)) {
        return ev::throwError(err);
    }
    return self;
}

Value nodeSetShaderAsync(Value self, std::span<const Value> args) {
    ev::Persistent promise(ev::createPromise());
    ParsedShaderArgs parsed;
    std::string err;
    if (!parseShaderModuleArgs(args, parsed, err)) {
        ev::Persistent errVal(makeJsError("TypeError", err));
        ev::rejectPromise(promise.get(), errVal.get());
        return promise.get();
    }

    auto nodeRef = std::make_shared<ev::Persistent>(self);
    auto promRef = std::make_shared<ev::Persistent>(promise.get());
    ev::Persistent cbFn(ev::makeFunction(
        [nodeRef, promRef, parsed](Value, std::span<const Value>) -> Value {
            std::string applyErr;
            auto* cell = unwrapSceneNodeCell(nodeRef->get());
            if (!applyShaderModuleImpl(cell, parsed, applyErr)) {
                ev::Persistent errVal(makeJsError("Error", applyErr));
                ev::rejectPromise(promRef->get(), errVal.get());
            } else {
                ev::resolvePromise(promRef->get(), nodeRef->get());
            }
            return ev::undefined();
        },
        0, ""));

    auto* cell = unwrapSceneNodeCell(self);
    ShaderModuleArgs sargs;
    sargs.source = parsed.source;
    sargs.file = parsed.file.empty() ? "hook.bk" : parsed.file;
    sargs.modules = parsed.modules;
    sargs.knobs = parsed.knobs;
    std::string prepErr;
    if (!prepareShaderModuleDirect(cell, sargs, cbFn.get(), prepErr)) {
        ev::Persistent errVal(makeJsError("Error", prepErr));
        ev::rejectPromise(promise.get(), errVal.get());
    }
    return promise.get();
}

Value nodeSetShaderKnobs(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isNull(args[0]) || !ev::isObject(args[0])) {
        return ev::throwTypeError("setShaderKnobs expects an object mapping knob names to numbers or booleans");
    }
    const ev::Persistent knobsObj(args[0]);
    std::vector<std::pair<std::string, double>> overrides;
    {
        const ev::Persistent keysArr(objectKeys(knobsObj.get()));
        uint32_t klen = satCast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
        overrides.reserve(klen);
        for (uint32_t i = 0; i < klen; ++i) {
            std::string k = ev::toUtf8(ev::getElement(keysArr.get(), i));
            Value v = ev::getProperty(knobsObj.get(), k);
            if (ev::isNumber(v)) {
                overrides.emplace_back(std::move(k), ev::toDouble(v));
            } else if (ev::isBool(v)) {
                overrides.emplace_back(std::move(k), ev::toBool(v) ? 1.0 : 0.0);
            } else {
                return ev::throwError("setShaderKnobs: knob '" + k + "' must be a number or boolean");
            }
        }
    }

    auto* cell = unwrapSceneNodeCell(self);
    auto* n = cell ? cell->node() : nullptr;
    auto* g = cell ? cell->graph() : nullptr;
    if (!n || !g) return ev::throwError("setShaderKnobs: node or scene destroyed");

    const scene::CustomShaderState* cs = nullptr;
    auto target = scene::SceneRenderer::CustomShaderTarget::Static;
    if (n->type() == scene::SceneNode::Type::Mesh) {
        auto* mn = static_cast<scene::MeshNode*>(n);
        cs = mn->customShader();
        if (mn->isVolume()) target = scene::SceneRenderer::CustomShaderTarget::Volume;
        else if (mn->asSkinnedMesh()) target = scene::SceneRenderer::CustomShaderTarget::Skinned;
    } else if (n->type() == scene::SceneNode::Type::InstancedMesh) {
        cs = static_cast<scene::InstancedMeshNode*>(n)->customShader();
        target = scene::SceneRenderer::CustomShaderTarget::Instanced;
    } else {
        return ev::throwError("setShaderKnobs: node is not a MeshNode or InstancedMeshNode");
    }
    if (!cs || !cs->isModule()) {
        return ev::throwError("setShaderKnobs: node has no custom shader module");
    }

    std::vector<std::pair<std::string, double>> merged = cs->knobs;
    for (const auto& [k, v] : overrides) {
        bool found = false;
        for (auto& ex : merged) {
            if (ex.first == k) { ex.second = v; found = true; break; }
        }
        if (!found) merged.emplace_back(k, v);
    }
    std::string err;
    bool hasVertex = false;
    if (!g->compileShaderModule(target, cs->module, cs->moduleFile, cs->modules, hasVertex, err, merged)) {
        return ev::throwError(err.empty() ? "knob specialization failed" : err);
    }
    if (n->type() == scene::SceneNode::Type::Mesh) {
        static_cast<scene::MeshNode*>(n)->setCustomShaderKnobs(std::move(overrides));
    } else {
        static_cast<scene::InstancedMeshNode*>(n)->setCustomShaderKnobs(std::move(overrides));
    }
    return self;
}

Value nodeShaderStats(Value self, std::span<const Value>) {
    auto* cell = unwrapSceneNodeCell(self);
    auto* n = cell ? cell->node() : nullptr;
    auto* g = cell ? cell->graph() : nullptr;
    if (!n || !g) return ev::null();
    scene::NodeShaderStats stats;
    if (!g->shaderStats(n->id(), stats)) return ev::null();

    auto stageToValue = [](const scene::ShaderStageStats& s) -> Value {
        ev::ArrayBuilder fns(s.functionCosts.size());
        const double whole = s.functionCosts.empty() ? 0.0 : double(s.functionCosts.front().total);
        for (size_t i = 0; i < s.functionCosts.size(); ++i) {
            const auto& c = s.functionCosts[i];
            ev::ObjectBuilder fb;
            fb.set("name", c.name);
            fb.set("self", static_cast<double>(c.self));
            fb.set("total", static_cast<double>(c.total));
            fb.set("share", whole > 0.0 ? c.total / whole : 0.0);
            fns.set(static_cast<uint32_t>(i), fb.get());
        }
        ev::ArrayBuilder execs(s.executables.size());
        for (size_t i = 0; i < s.executables.size(); ++i) {
            const auto& ex = s.executables[i];
            ev::ObjectBuilder eb;
            eb.set("name", ex.name);
            eb.set("description", ex.description);
            if (ex.isBool) eb.set("value", ex.uval != 0);
            else if (ex.isFloat) eb.set("value", ex.fval);
            else if (ex.ival < 0) eb.set("value", static_cast<double>(ex.ival));
            else eb.set("value", static_cast<double>(ex.uval));
            execs.set(static_cast<uint32_t>(i), eb.get());
        }
        ev::ObjectBuilder sb;
        sb.set("spirvBytes", static_cast<double>(s.spirvBytes));
        sb.set("instructions", static_cast<double>(s.instructions));
        sb.set("arithmetic", static_cast<double>(s.arithmetic));
        sb.set("samples", static_cast<double>(s.samples));
        sb.set("loads", static_cast<double>(s.loads));
        sb.set("stores", static_cast<double>(s.stores));
        sb.set("branches", static_cast<double>(s.branches));
        sb.set("loops", static_cast<double>(s.loops));
        sb.set("functions", fns.get());
        sb.set("sgprs", static_cast<double>(s.sgprs));
        sb.set("vgprs", static_cast<double>(s.vgprs));
        sb.set("scratchBytes", static_cast<double>(s.scratchBytes));
        sb.set("executables", execs.get());
        return sb.get();
    };
    auto statsToValue = [&](const scene::NodeShaderStats& st) -> Value {
        ev::ObjectBuilder o;
        if (st.fragment.present) {
            ev::Persistent fv(stageToValue(st.fragment));
            o.set("fragment", fv.get());
        }
        if (st.vertex.present) {
            ev::Persistent vv(stageToValue(st.vertex));
            o.set("vertex", vv.get());
        }
        if (st.nearStage.present) {
            ev::Persistent nv(stageToValue(st.nearStage));
            o.set("near", nv.get());
        }
        return o.get();
    };
    ev::ObjectBuilder out;
    if (stats.fragment.present) {
        ev::Persistent fv(stageToValue(stats.fragment));
        out.set("fragment", fv.get());
    }
    if (stats.vertex.present) {
        ev::Persistent vv(stageToValue(stats.vertex));
        out.set("vertex", vv.get());
    }
    if (stats.nearStage.present) {
        ev::Persistent nv(stageToValue(stats.nearStage));
        out.set("near", nv.get());
    }
    if (!stats.lods.empty()) {
        ev::ArrayBuilder lodsArr(stats.lods.size());
        for (size_t i = 0; i < stats.lods.size(); ++i) {
            ev::Persistent lv(statsToValue(stats.lods[i]));
            lodsArr.set(static_cast<uint32_t>(i), lv.get());
        }
        ev::Persistent lodsVal(lodsArr.get());
        out.set("lods", lodsVal.get());
    }
    return out.get();
}

int32_t textureFormatCode(Value formatVal) {
    if (ev::isUndefined(formatVal)) return 0;
    if (!ev::isString(formatVal)) return -1;
    std::string f = ev::toUtf8(formatVal);
    if (f == "float32") return 0;
    if (f == "unorm8") return 1;
    if (f == "unorm16") return 2;
    if (f == "float16") return 3;
    return -1;
}

bool setShaderTextureImpl(scene::SceneNode* n, const char* name, int32_t x, int32_t y,
                          int32_t width, int32_t height, const float* data, uint32_t dataCount,
                          bool mipmap, bool isSub, bool repeat, int32_t layers, bool volume,
                          int32_t channels, int32_t format) {
    if (!n || !name) return false;
    if (channels != 1 && channels != 2 && channels != 4) {
        ev::throwRangeError("setShaderTexture: channels must be 1, 2 or 4");
        return false;
    }
    if (format < 0 || format > 3) {
        ev::throwRangeError("setShaderTexture: format is 'float32', 'unorm8', 'unorm16' or 'float16'");
        return false;
    }
    auto encode = [&](auto* mn) -> bool {
        if (isSub || width <= 0 || height <= 0) return true;
        return mn->setCustomShaderTextureEncoding(name, static_cast<scene::MeshNode::UserTexture::Encoding>(format));
    };
    auto apply = [&](auto* mn) -> bool {
        if (volume && isSub) {
            ev::throwTypeError("setShaderTexture: a 3D slot (depth) is written whole, not by sub-rects");
            return false;
        }
        if (layers > 0 && !isSub) {
            if (width <= 0 || height <= 0) {
                mn->clearCustomShaderTexture(name);
                return true;
            }
            const uint64_t slice = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) *
                                   static_cast<uint64_t>(channels);
            if (!data || static_cast<uint64_t>(dataCount) < slice * static_cast<uint64_t>(layers)) {
                ev::throwRangeError("setShaderTexture: data holds fewer than width * height * channels * layers floats");
                return false;
            }
            if (!mn->setCustomShaderTextureArray(name, width, height, layers, channels, mipmap, repeat, false, volume))
                return false;
            for (int32_t l = 0; l < layers; ++l)
                if (!mn->setCustomShaderTextureArrayLayer(name, l, data + slice * static_cast<uint64_t>(l)))
                    return false;
            return true;
        }
        uint64_t texel = static_cast<uint64_t>(channels);
        if (isSub) {
            for (const auto& t : mn->customShaderTextures()) {
                if (t.name == name) { texel = static_cast<uint64_t>(std::max(t.channels, 1)); break; }
            }
        }
        if (width > 0 && height > 0 && data &&
            static_cast<uint64_t>(dataCount) <
                static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * texel) {
            ev::throwRangeError("setShaderTexture: data holds fewer than width * height * channels floats");
            return false;
        }
        if (isSub) {
            return mn->updateCustomShaderTexture(name, x, y, width, height, data);
        }
        return mn->setCustomShaderTexture(name, width, height, data, mipmap, repeat, false, channels);
    };
    if (n->type() == scene::SceneNode::Type::Mesh) {
        auto* mn = static_cast<scene::MeshNode*>(n);
        return apply(mn) && encode(mn);
    }
    if (n->type() == scene::SceneNode::Type::InstancedMesh) {
        auto* mn = static_cast<scene::InstancedMeshNode*>(n);
        return apply(mn) && encode(mn);
    }
    return false;
}

Value nodeSetShaderTexture(Value self, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isString(args[0]) || !ev::isObject(args[1]))
        return ev::throwTypeError("setShaderTexture: expected (name, { data or buffer, width, height, ... })");
    std::string name = ev::toUtf8(args[0]);
    if (name.empty()) return ev::throwTypeError("setShaderTexture: the name is empty");

    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setShaderTexture", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::InstancedMesh});
    const ev::Persistent opts(args[1]);

    Value depthV = ev::getProperty(opts.get(), "depth");
    Value layersV = ev::getProperty(opts.get(), "layers");
    const bool volume = !ev::isUndefined(depthV);
    if (volume && !ev::isUndefined(layersV)) {
        return ev::throwTypeError("setShaderTexture: layers or depth, not both");
    }
    int32_t width = satCast<int32_t>(ev::toDouble(ev::getProperty(opts.get(), "width")));
    int32_t height = satCast<int32_t>(ev::toDouble(ev::getProperty(opts.get(), "height")));
    int32_t layers = volume ? satCast<int32_t>(ev::toDouble(depthV))
                            : satCast<int32_t>(ev::toDouble(layersV));
    if (volume && layers <= 0 && width > 0) {
        return ev::throwRangeError("setShaderTexture: depth must be positive");
    }

    Value chV = ev::getProperty(opts.get(), "channels");
    int32_t channels = ev::toBool(chV) ? satCast<int32_t>(ev::toDouble(chV)) : 1;
    bool repeat = ev::toBool(ev::getProperty(opts.get(), "repeat"));
    bool mipmap = ev::toBool(ev::getProperty(opts.get(), "mipmap"));

    Value formatV = ev::getProperty(opts.get(), "format");
    int32_t format = textureFormatCode(formatV);
    if (format < 0) {
        return ev::throwRangeError("setShaderTexture: format is 'float32', 'unorm8', 'unorm16' or 'float16'");
    }

    Value bufV = ev::getProperty(opts.get(), "buffer");
    if (ev::toBool(bufV)) {
        Value atlasV = ev::getProperty(opts.get(), "atlas");
        int32_t atlas = ev::isUndefined(atlasV) ? 1 : satCast<int32_t>(ev::toDouble(atlasV));
        auto buffer = computeBufferOf(bufV);
        if (!buffer) {
            return ev::throwTypeError("setShaderTexture: buffer is not a KernelBuffer (bro.kernel.createBuffer)");
        }
        if (!n || (n->type() != scene::SceneNode::Type::Mesh && n->type() != scene::SceneNode::Type::InstancedMesh)) {
            return self;
        }
        if (channels != 1 && channels != 2 && channels != 4) {
            return ev::throwRangeError("setShaderTexture: channels must be 1, 2 or 4 for a buffer");
        }
        using Enc = scene::MeshNode::UserTexture::Encoding;
        const Enc enc = static_cast<Enc>(format);
        if (atlas < 1 || (atlas > 1 && (volume || layers <= 0))) {
            return ev::throwRangeError("setShaderTexture: atlas is at least 1, and above 1 only for layers");
        }
        if (mipmap && atlas > 1) {
            return ev::throwRangeError("setShaderTexture: a buffer's atlas slot has no mipmap");
        }
        const uint64_t bytes = static_cast<uint64_t>(std::max(width, 0)) * static_cast<uint64_t>(std::max(height, 0)) *
                               static_cast<uint64_t>(std::max(layers, 1)) * static_cast<uint64_t>(channels) *
                               static_cast<uint64_t>(scene::MeshNode::encodingBytes(enc));
        if (buffer->size() < bytes) {
            return ev::throwRangeError("setShaderTexture: the buffer holds fewer than width * height * layers texels");
        }
        if (n->type() == scene::SceneNode::Type::Mesh) {
            static_cast<scene::MeshNode*>(n)->setCustomShaderTextureBuffer(
                name.c_str(), width, height, layers, channels, std::move(buffer), repeat, volume, enc, atlas, mipmap);
        } else {
            static_cast<scene::InstancedMeshNode*>(n)->setCustomShaderTextureBuffer(
                name.c_str(), width, height, layers, channels, std::move(buffer), repeat, volume, enc, atlas, mipmap);
        }
        return self;
    }

    Value xV = ev::getProperty(opts.get(), "x");
    Value yV = ev::getProperty(opts.get(), "y");
    const bool isSub = !ev::isUndefined(xV) || !ev::isUndefined(yV);
    const int32_t x = ev::toBool(xV) ? satCast<int32_t>(ev::toDouble(xV)) : 0;
    const int32_t y = ev::toBool(yV) ? satCast<int32_t>(ev::toDouble(yV)) : 0;

    Value dataV = ev::getProperty(opts.get(), "data");
    if (auto ta = ev::typedArrayInfo(dataV);
        ta.data && (ta.elementKind == ev::elements::Uint8 || ta.elementKind == ev::elements::Uint8Clamped)) {
        if (isSub) {
            return ev::throwTypeError("setShaderTexture: bytes write a whole slot, not a sub-rect");
        }
        if (!ev::isUndefined(formatV) && format != 1) {
            return ev::throwRangeError("setShaderTexture: bytes are kept as 'unorm8'");
        }
        if (!n || (n->type() != scene::SceneNode::Type::Mesh && n->type() != scene::SceneNode::Type::InstancedMesh)) {
            return self;
        }
        if (channels != 1 && channels != 2 && channels != 4) {
            return ev::throwRangeError("setShaderTexture: channels must be 1, 2 or 4");
        }
        std::shared_ptr<const scene::SharedTexels> texels;
        if (width > 0 && height > 0) {
            const scene::TexelShape shape{width, height, std::max(layers, 0), channels, mipmap, repeat, volume};
            if (ta.elementCount < shape.bytes()) {
                return ev::throwRangeError("setShaderTexture: data holds fewer than width * height * channels * layers bytes");
            }
            texels = scene::shareTexels(shape, ta.data);
        }
        if (n->type() == scene::SceneNode::Type::Mesh) {
            static_cast<scene::MeshNode*>(n)->setCustomShaderTextureBytes(name, std::move(texels));
        } else {
            static_cast<scene::InstancedMeshNode*>(n)->setCustomShaderTextureBytes(name, std::move(texels));
        }
        return self;
    }

    std::vector<float> fdata;
    if (ev::toBool(dataV)) readFloatVector(dataV, fdata);
    setShaderTextureImpl(n, name.c_str(), x, y, width, height, fdata.data(), static_cast<uint32_t>(fdata.size()),
                         mipmap, isSub, repeat, layers, volume, channels, format);
    return self;
}

Value nodeSetShaderBuffer(Value self, std::span<const Value> args) {
    if (args.empty() || !ev::isString(args[0]) || ev::toUtf8(args[0]).empty())
        return ev::throwTypeError("setShaderBuffer: expected (name, buffer)");
    std::string name = ev::toUtf8(args[0]);
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setShaderBuffer", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    Value bufV = args.size() > 1 ? args[1] : ev::undefined();
    std::shared_ptr<bro::render::ComputeBuffer> buffer;
    if (!ev::isNull(bufV) && !ev::isUndefined(bufV)) {
        buffer = computeBufferOf(bufV);
        if (!buffer) {
            return ev::throwTypeError("setShaderBuffer: the buffer is not a KernelBuffer (bro.kernel.createBuffer)");
        }
    }
    if (n->type() == scene::SceneNode::Type::Mesh) {
        static_cast<scene::MeshNode*>(n)->setCustomShaderBuffer(name.c_str(), std::move(buffer));
    } else if (n->type() == scene::SceneNode::Type::InstancedMesh) {
        static_cast<scene::InstancedMeshNode*>(n)->setCustomShaderBuffer(name.c_str(), std::move(buffer));
    }
    return self;
}

Value nodeSetInstanceCountBuffer(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setInstanceCountBuffer", {scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    Value bufV = args.empty() ? ev::undefined() : args[0];
    int32_t word = args.size() > 1 ? satCast<int32_t>(ev::toDouble(args[1])) : 0;
    std::shared_ptr<bro::render::ComputeBuffer> buffer;
    if (!ev::isNull(bufV) && !ev::isUndefined(bufV)) {
        buffer = computeBufferOf(bufV);
        if (!buffer) {
            return ev::throwTypeError("setInstanceCountBuffer: the buffer is not a KernelBuffer (bro.kernel.createBuffer)");
        }
        if (word < 0 || (static_cast<uint64_t>(word) + 1) * 4 > buffer->size()) {
            return ev::throwRangeError("setInstanceCountBuffer: the word is outside the buffer");
        }
    }
    static_cast<scene::InstancedMeshNode*>(n)->setInstanceCountBuffer(
        std::move(buffer), static_cast<uint32_t>(word < 0 ? 0 : word));
    return self;
}

Value nodeSetInstanceRows(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setInstanceRows", {scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    auto* m = static_cast<scene::InstancedMeshNode*>(n);
    const Value bufV = args.empty() ? ev::undefined() : args[0];
    if (ev::isNull(bufV) || ev::isUndefined(bufV)) {
        m->setInstanceRows(nullptr, 0);
        return self;
    }
    std::shared_ptr<bro::render::ComputeBuffer> buffer = computeBufferOf(bufV);
    size_t inferredCount = 0;
    if (!buffer) {
        brotensor::Tensor* t = brotensor::api::getTensorFromHandle(bufV);
        if (!t && ev::isObject(bufV)) {
            ev::Persistent root(bufV);
            buffer = computeBufferOf(ev::getProperty(root.get(), "buffer"));
            t = brotensor::api::getTensorFromHandle(ev::getProperty(root.get(), "tensor"));
            if (buffer && t && t->cols == 16 && t->rows > 0) {
                inferredCount = static_cast<size_t>(t->rows);
            }
        }
        if (!buffer && t) {
            if (t->cols != 16 || t->rows <= 0 || t->dtype != brotensor::Dtype::FP32) {
                return ev::throwTypeError("setInstanceRows: GpuTensor must be (N, 16) FP32");
            }
            inferredCount = static_cast<size_t>(t->rows);
            buffer = lookupSharedComputeBufferForTensor(*t);
            if (!buffer) {
                auto* comp = engineCompute();
                auto* vkCtx = engineVulkanContext();
                if (!comp || !vkCtx) {
                    return ev::throwError("setInstanceRows: GPU compute unavailable for non-shared GpuTensor");
                }
                const size_t nbytes = static_cast<size_t>(t->rows) * 16u * sizeof(float);
                std::string err;
                buffer = comp->createBuffer(nbytes, &err);
                if (!buffer) return ev::throwError("setInstanceRows: " + err);
                comp->flush();
                if (!copyTensorToComputeBuffer(vkCtx, *t, *buffer, 0, nbytes, &err)) {
                    return ev::throwError("setInstanceRows: " + err);
                }
            }
        }
    }
    if (!buffer) return ev::throwTypeError("setInstanceRows: expected KernelBuffer, SharedBuffer, or (N, 16) FP32 GpuTensor");
    constexpr double kRowBytes = 16 * sizeof(float);
    const double held = std::floor(static_cast<double>(buffer->size()) / kRowBytes);
    const double defaultCount = inferredCount > 0 ? static_cast<double>(inferredCount) : held;
    const double count = args.size() > 1 && !ev::isUndefined(args[1]) ? ev::toDouble(args[1]) : defaultCount;
    if (!(count >= 0.0 && count <= held && count == std::floor(count)))
        return ev::throwRangeError("setInstanceRows: the count is past the rows the buffer holds (64 bytes a row)");
    m->setInstanceRows(std::move(buffer), static_cast<size_t>(count));
    return self;
}

// setInstanceBlocks(per, boxes): six numbers a box, a box with its min past
// its max a block with nothing in it; per null takes them away.
Value nodeSetInstanceBlocks(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setInstanceBlocks", {scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    auto* m = static_cast<scene::InstancedMeshNode*>(n);
    if (args.empty() || ev::isNull(args[0]) || ev::isUndefined(args[0])) {
        m->setInstanceBlocks(nullptr);
        return self;
    }
    const double per = ev::toDouble(args[0]);
    std::vector<double> v;
    if (!(per >= 1.0 && per <= 16777216.0 && per == std::floor(per)))
        return ev::throwRangeError("setInstanceBlocks: the rows a block are a whole number, 1 or more");
    if (args.size() < 2 || !readSceneDoubles(args[1], v) || v.size() % 6 != 0)
        return ev::throwTypeError("setInstanceBlocks: the boxes are six numbers each (min x, y, z, max x, y, z)");
    std::vector<bromath::AABB3> boxes(v.size() / 6);
    for (size_t b = 0; b < boxes.size(); ++b) {
        const auto f = [&](size_t i) { return static_cast<float>(v[6 * b + i]); };
        boxes[b] = {{f(0), f(1), f(2)}, {f(3), f(4), f(5)}};
    }
    m->setInstanceBlocks(std::make_unique<const scene::InstanceBlocks>(static_cast<uint32_t>(per), std::move(boxes)));
    return self;
}

Value nodeSetInstanceCullSpheres(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setInstanceCullSpheres", {scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    Value bufV = args.empty() ? ev::undefined() : args[0];
    double maxDist = 0.0, fade = 0.0, minDist = 0.0;
    if (args.size() > 1 && ev::isObject(args[1])) {
        const ev::Persistent opts(args[1]);
        Value mdV = ev::getProperty(opts.get(), "maxDistance");
        Value fV = ev::getProperty(opts.get(), "fade");
        Value mnV = ev::getProperty(opts.get(), "minDistance");
        if (!ev::isUndefined(mdV) && !ev::isNull(mdV)) maxDist = ev::toDouble(mdV);
        if (!ev::isUndefined(fV) && !ev::isNull(fV)) fade = ev::toDouble(fV);
        if (!ev::isUndefined(mnV) && !ev::isNull(mnV)) minDist = ev::toDouble(mnV);
    }
    std::shared_ptr<bro::render::ComputeBuffer> buffer;
    if (!ev::isNull(bufV) && !ev::isUndefined(bufV)) {
        buffer = computeBufferOf(bufV);
        if (!buffer) {
            return ev::throwTypeError("setInstanceCullSpheres: the buffer is not a KernelBuffer (bro.kernel.createBuffer)");
        }
    }
    if (!(maxDist >= 0.0) || !(fade >= 0.0 && fade <= 1.0) || !(minDist >= 0.0)) {
        return ev::throwRangeError("setInstanceCullSpheres: maxDistance and minDistance are 0 or more and fade from 0 to 1");
    }
    static_cast<scene::InstancedMeshNode*>(n)->setInstanceCullSpheres(
        std::move(buffer), static_cast<float>(maxDist), static_cast<float>(fade), static_cast<float>(minDist));
    return self;
}

Value nodeSetVertexBuffer(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n || n->type() != scene::SceneNode::Type::Mesh) {
        return ev::throwTypeError("setVertexBuffer: node is not a MeshNode");
    }
    auto* mn = static_cast<scene::MeshNode*>(n);
    if (args.empty() || ev::isNull(args[0]) || ev::isUndefined(args[0])) {
        mn->setExternalVertexBuffer(nullptr, std::nullopt);
        return self;
    }
    auto buffer = computeBufferOf(args[0]);
    if (!buffer) {
        return ev::throwTypeError("setVertexBuffer: first argument must be a KernelBuffer or null");
    }
    std::optional<bromath::AABB3> bounds;
    bool anew = false;
    if (args.size() > 1 && ev::isObject(args[1])) {
        Rooted bObj(args[1]);
        anew = ev::toBool(ev::getProperty(bObj.get(), "anew"));
        Value inner = ev::getProperty(bObj.get(), "bounds");
        Rooted target(ev::isObject(inner) ? inner : bObj.get());
        std::vector<double> bmin, bmax;
        if (readSceneDoubles(ev::getProperty(target.get(), "min"), bmin) &&
            readSceneDoubles(ev::getProperty(target.get(), "max"), bmax) &&
            bmin.size() >= 3 && bmax.size() >= 3) {
            bounds = bromath::AABB3{
                {static_cast<float>(std::min(bmin[0], bmax[0])),
                 static_cast<float>(std::min(bmin[1], bmax[1])),
                 static_cast<float>(std::min(bmin[2], bmax[2]))},
                {static_cast<float>(std::max(bmin[0], bmax[0])),
                 static_cast<float>(std::max(bmin[1], bmax[1])),
                 static_cast<float>(std::max(bmin[2], bmax[2]))}};
        }
    }
    mn->setExternalVertexBuffer(std::move(buffer), bounds, anew);
    return self;
}

Value nodeSetCullBounds(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setCullBounds", {scene::SceneNode::Type::InstancedMesh});
    if (!n) return self;
    auto* m = static_cast<scene::InstancedMeshNode*>(n);
    if (args.empty() || !ev::toBool(args[0])) {
        m->setCullBounds(std::nullopt);
        return self;
    }
    const bromath::Vec3 a = requireVec3(args[0], "setCullBounds", "min");
    const bromath::Vec3 b = requireVec3(args.size() > 1 ? args[1] : ev::undefined(), "setCullBounds", "max");
    m->setCullBounds(bromath::AABB3{{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
                                    {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}});
    return self;
}

// editBoxes(boxes): where an edit (a binding set again) changed what the node
// casts, six numbers a box (min x, y, z, max x, y, z; world space).
Value nodeEditBoxes(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    std::vector<double> v;
    if (args.empty() || !readSceneDoubles(args[0], v) || v.size() % 6 != 0)
        return ev::throwTypeError("editBoxes: the boxes are six numbers each (min x, y, z, max x, y, z)");
    if (!n) return self;
    if (v.empty()) n->addEditBox(bromath::aempty3());
    for (size_t k = 0; k + 6 <= v.size(); k += 6) {
        const auto f = [&](size_t i) { return static_cast<float>(v[k + i]); };
        n->addEditBox(bromath::AABB3{{std::min(f(0), f(3)), std::min(f(1), f(4)), std::min(f(2), f(5))},
                                     {std::max(f(0), f(3)), std::max(f(1), f(4)), std::max(f(2), f(5))}});
    }
    return self;
}

}  // namespace

void installSceneShaderMethods(ev::ClassBinding<HostSceneNodeCell>& sn) {
    sn.rawProp("hasShader", [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        if (n && n->type() == scene::SceneNode::Type::Mesh)
            return ev::fromBool(static_cast<scene::MeshNode*>(n)->hasCustomShader());
        if (n && n->type() == scene::SceneNode::Type::InstancedMesh)
            return ev::fromBool(static_cast<scene::InstancedMeshNode*>(n)->hasCustomShader());
        return ev::fromBool(false);
    });
    sn.rawMethod("clearShader", 0, [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "clearShader", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::InstancedMesh});
        if (n && n->type() == scene::SceneNode::Type::Mesh)
            static_cast<scene::MeshNode*>(n)->clearCustomShader();
        else if (n && n->type() == scene::SceneNode::Type::InstancedMesh)
            static_cast<scene::InstancedMeshNode*>(n)->clearCustomShader();
        return self;
    });
    sn.rawMethod("setShader", 4, nodeSetShaderModule);
    sn.rawMethod("setShaderModule", 4, nodeSetShaderModule);
    sn.rawMethod("setShaderAsync", 4, nodeSetShaderAsync);
    sn.rawMethod("setShaderKnobs", 1, nodeSetShaderKnobs);
    sn.rawMethod("shaderStats", 0, nodeShaderStats);
    sn.rawMethod("setShaderUniform", 2, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || !ev::isString(args[0]))
            return ev::throwTypeError("setShaderUniform expects a uniform name");
        std::string name = ev::toUtf8(args[0]);
        if (name.empty()) return ev::throwTypeError("setShaderUniform expects a uniform name");
        std::vector<double> vals;
        Value v = args.size() > 1 ? args[1] : ev::undefined();
        if (!parseUniformNumericValue(v, vals))
            return ev::throwTypeError("Uniform values must be numeric");
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "setShaderUniform", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::InstancedMesh});
        applyShaderUniform(n, name, vals);
        return self;
    });
    sn.rawMethod("setShaderBuffer", 2, nodeSetShaderBuffer);
    sn.rawMethod("setVertexBuffer", 2, nodeSetVertexBuffer);
    sn.rawMethod("setInstanceCountBuffer", 2, nodeSetInstanceCountBuffer);
    sn.rawMethod("setInstanceRows", 2, nodeSetInstanceRows);
    sn.rawMethod("setInstanceBlocks", 2, nodeSetInstanceBlocks);
    sn.rawMethod("setInstanceCullSpheres", 2, nodeSetInstanceCullSpheres);
    sn.rawMethod("setShaderTexture", 2, nodeSetShaderTexture);
    sn.rawMethod("setCullMode", 1, [](Value self, std::span<const Value> args) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "setCullMode", {scene::SceneNode::Type::Mesh});
        if (!n) return self;
        auto* mn = static_cast<scene::MeshNode*>(n);
        const std::string s = args.empty() || ev::isUndefined(args[0]) ? "back" : ev::toUtf8(args[0]);
        if (s != "none" && s != "front" && s != "back")
            return ev::throwTypeError("setCullMode: expected 'back', 'front' or 'none', got '" + s + "'");
        if (s == "none") { mn->setTwoSided(true); mn->setFrontCull(false); }
        else if (s == "front") { mn->setTwoSided(false); mn->setFrontCull(true); }
        else { mn->setTwoSided(false); mn->setFrontCull(false); }
        return self;
    });
    sn.rawMethod("setCullBounds", 2, nodeSetCullBounds);
    sn.rawMethod("editBoxes", 1, nodeEditBoxes);
}

}  // namespace bro::bronze_host
