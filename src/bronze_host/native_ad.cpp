// bro.ad: native differentiable JavaScript compiled via Bronze AST -> Brass MIR AD -> KernelJit.
// Exposes: grad, valueAndGrad, jvp, vjp, hvp, verify.
#include "bronze_host/host_bro_namespaces.h"

#include "codegen-brass/js_autodiff.h"
#include "embed/embed.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace bronze::autodiff;

std::string extractFnSource(Value fnVal, std::string& errOut) {
    if (ev::isString(fnVal)) return ev::toUtf8(fnVal);
    if (!ev::isFunction(fnVal)) {
        errOut = "bro.ad: first argument must be a JavaScript function or source string";
        return {};
    }
    ev::Persistent fnP(fnVal);
    Value toStr = ev::getProperty(fnP.get(), "toString");
    if (!ev::isFunction(toStr)) {
        errOut = "bro.ad: function has no toString()";
        return {};
    }
    ev::CallResult r = ev::call(toStr, fnP.get(), {});
    if (r.thrown || !ev::isString(r.value)) {
        errOut = "bro.ad: failed to obtain function source via toString()";
        return {};
    }
    return ev::toUtf8(r.value);
}

JsAdOptions parseAdOpts(Value optsVal, bool compileHvp, bool verify) {
    JsAdOptions opts;
    opts.compileHvp = compileHvp;
    opts.verify = verify;
    if (!ev::isObject(optsVal)) return opts;
    ev::Persistent obj(optsVal);
    Value ml = ev::getProperty(obj.get(), "maxLoopIters");
    if (ev::isNumber(ml)) opts.maxLoopIters = static_cast<uint32_t>(std::max(1.0, ev::toDouble(ml)));
    Value cs = ev::getProperty(obj.get(), "checkpointSlots");
    if (ev::isNumber(cs)) opts.checkpointSlots = static_cast<uint32_t>(std::max(0.0, ev::toDouble(cs)));
    Value sl = ev::getProperty(obj.get(), "checkpointSegLen");
    if (ev::isNumber(sl)) opts.checkpointSegLen = static_cast<uint32_t>(std::max(1.0, ev::toDouble(sl)));
    Value ns = ev::getProperty(obj.get(), "nanSafe");
    if (ev::isBool(ns)) opts.nanSafe = ev::toBool(ns);
    Value smt = ev::getProperty(obj.get(), "exportSmt2");
    if (ev::isBool(smt)) opts.exportSmt2 = ev::toBool(smt);
    Value pk = ev::getProperty(obj.get(), "paramKinds");
    if (ev::isObject(pk)) {
        ev::Persistent arr(pk);
        const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
        for (uint32_t i = 0; i < n; ++i) {
            std::string k = ev::toUtf8(ev::getElement(arr.get(), i));
            if (k == "f64[]" || k == "Float64Array") opts.paramKinds.push_back(JsParamKind::Float64Array);
            else if (k == "f32[]" || k == "Float32Array") opts.paramKinds.push_back(JsParamKind::Float32Array);
            else if (k == "i32" || k == "int") opts.paramKinds.push_back(JsParamKind::Int32);
            else opts.paramKinds.push_back(JsParamKind::ScalarF64);
        }
    }
    return opts;
}

std::vector<JsParamKind> inferKindsFromArgs(std::span<const Value> callArgs) {
    std::vector<JsParamKind> kinds;
    kinds.reserve(callArgs.size());
    for (Value v : callArgs) {
        if (auto ta = ev::typedArrayInfo(v)) {
            if (ta.elementKind == ev::elements::Float32) kinds.push_back(JsParamKind::Float32Array);
            else kinds.push_back(JsParamKind::Float64Array);
        } else {
            kinds.push_back(JsParamKind::ScalarF64);
        }
    }
    return kinds;
}

std::string makeCacheKey(const std::string& src, const std::vector<JsParamKind>& kinds, const JsAdOptions& opts) {
    std::string k = src;
    k += "|k=";
    for (auto pk : kinds) k.push_back(static_cast<char>('0' + static_cast<int>(pk)));
    k += "|cs=" + std::to_string(opts.checkpointSlots);
    k += "|ml=" + std::to_string(opts.maxLoopIters);
    k += "|ns=" + std::to_string(opts.nanSafe ? 1 : 0);
    k += "|h=" + std::to_string(opts.compileHvp ? 1 : 0);
    k += "|v=" + std::to_string(opts.verify ? 1 : 0);
    return k;
}

struct CachedAdHandle {
    std::string src;
    JsAdOptions baseOpts;
    std::unordered_map<std::string, std::shared_ptr<CompiledJsAd>> cache;

    std::shared_ptr<CompiledJsAd> getOrCompile(const std::vector<JsParamKind>& kinds, std::string& errOut) {
        JsAdOptions o = baseOpts;
        if (o.paramKinds.empty()) o.paramKinds = kinds;
        const std::string key = makeCacheKey(src, o.paramKinds, o);
        if (auto it = cache.find(key); it != cache.end()) return it->second;
        auto compiled = compileJsAutodiff(src, o);
        if (!compiled || !compiled->ok) {
            errOut = compiled ? compiled->error : "bro.ad: compilation failed";
            return nullptr;
        }
        cache.emplace(key, compiled);
        return compiled;
    }
};

struct PackedCallBuffers {
    std::vector<uint64_t> argSlots;
    std::vector<int32_t> lens;
    std::vector<std::vector<double>> f64Copies;
    std::vector<std::vector<float>> f32Copies;

    bool pack(std::span<const Value> jsArgs, const std::vector<JsParamKind>& kinds, std::string& errOut) {
        if (jsArgs.size() < kinds.size()) {
            errOut = "bro.ad: expected " + std::to_string(kinds.size()) + " arguments, got " + std::to_string(jsArgs.size());
            return false;
        }
        argSlots.assign(kinds.size(), 0);
        lens.assign(kinds.size(), 0);
        f64Copies.resize(kinds.size());
        f32Copies.resize(kinds.size());
        for (size_t i = 0; i < kinds.size(); ++i) {
            if (kinds[i] == JsParamKind::ScalarF64) {
                double d = ev::toDouble(jsArgs[i]);
                argSlots[i] = std::bit_cast<uint64_t>(d);
            } else if (kinds[i] == JsParamKind::Int32) {
                int32_t iv = static_cast<int32_t>(ev::toDouble(jsArgs[i]));
                argSlots[i] = static_cast<uint64_t>(static_cast<uint32_t>(iv));
            } else if (kinds[i] == JsParamKind::Float64Array) {
                auto ta = ev::typedArrayInfo(jsArgs[i]);
                if (!ta || ta.elementKind != ev::elements::Float64) {
                    errOut = "bro.ad: argument " + std::to_string(i) + " must be a Float64Array";
                    return false;
                }
                f64Copies[i].resize(ta.elementCount);
                if (ta.elementCount > 0) std::memcpy(f64Copies[i].data(), ta.data, ta.byteLength);
                argSlots[i] = reinterpret_cast<uint64_t>(f64Copies[i].data());
                lens[i] = static_cast<int32_t>(ta.elementCount);
            } else if (kinds[i] == JsParamKind::Float32Array) {
                auto ta = ev::typedArrayInfo(jsArgs[i]);
                if (!ta || ta.elementKind != ev::elements::Float32) {
                    errOut = "bro.ad: argument " + std::to_string(i) + " must be a Float32Array";
                    return false;
                }
                f32Copies[i].resize(ta.elementCount);
                if (ta.elementCount > 0) std::memcpy(f32Copies[i].data(), ta.data, ta.byteLength);
                argSlots[i] = reinterpret_cast<uint64_t>(f32Copies[i].data());
                lens[i] = static_cast<int32_t>(ta.elementCount);
            }
        }
        return true;
    }
};

struct GradOutputBuffers {
    std::vector<double> scalarBufs;
    std::vector<std::vector<double>> f64Bufs;
    std::vector<std::vector<float>> f32Bufs;
    std::vector<void*> ptrs;

    void init(const CompiledJsAd& ad, const std::vector<int32_t>& lens) {
        const size_t na = ad.activeParamIndices.size();
        scalarBufs.assign(na, 0.0);
        f64Bufs.resize(na);
        f32Bufs.resize(na);
        ptrs.resize(na, nullptr);
        for (size_t k = 0; k < na; ++k) {
            const size_t pi = ad.activeParamIndices[k];
            const JsParamKind kind = ad.paramKinds[pi];
            if (kind == JsParamKind::ScalarF64) {
                ptrs[k] = &scalarBufs[k];
            } else if (kind == JsParamKind::Float64Array) {
                f64Bufs[k].assign(static_cast<size_t>(std::max(lens[pi], 0)), 0.0);
                ptrs[k] = f64Bufs[k].data();
            } else if (kind == JsParamKind::Float32Array) {
                f32Bufs[k].assign(static_cast<size_t>(std::max(lens[pi], 0)), 0.0f);
                ptrs[k] = f32Bufs[k].data();
            }
        }
    }

    Value toJsValue(const CompiledJsAd& ad) const {
        const size_t na = ad.activeParamIndices.size();
        auto elemVal = [&](size_t k) -> Value {
            const size_t pi = ad.activeParamIndices[k];
            const JsParamKind kind = ad.paramKinds[pi];
            if (kind == JsParamKind::ScalarF64) return ev::fromDouble(scalarBufs[k]);
            if (kind == JsParamKind::Float64Array) {
                ev::Persistent ta(ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(f64Bufs[k].size())));
                if (!f64Bufs[k].empty()) {
                    ev::fillTypedArray(ta.get(), {reinterpret_cast<const uint8_t*>(f64Bufs[k].data()),
                                                  f64Bufs[k].size() * sizeof(double)});
                }
                return ta.get();
            }
            ev::Persistent ta(ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(f32Bufs[k].size())));
            if (!f32Bufs[k].empty()) {
                ev::fillTypedArray(ta.get(), {reinterpret_cast<const uint8_t*>(f32Bufs[k].data()),
                                              f32Bufs[k].size() * sizeof(float)});
            }
            return ta.get();
        };
        if (na == 1) return elemVal(0);
        ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(na)));
        for (size_t k = 0; k < na; ++k) {
            ev::Persistent item(elemVal(k));
            arr.set(ev::setElement(arr.get(), static_cast<uint32_t>(k), item.get()));
        }
        return arr.get();
    }
};

std::vector<Value> readArrayArg(Value v, bool& ok) {
    ok = false;
    if (!ev::isObject(v)) return {};
    ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return {};
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(lenV));
    std::vector<Value> out;
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) out.push_back(ev::getElement(arr.get(), i));
    ok = true;
    return out;
}

Value makeGradClosure(std::span<const Value> args, bool withValue) {
    if (args.empty()) return ev::throwTypeError("bro.ad: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    auto handle = std::make_shared<CachedAdHandle>();
    handle->src = std::move(src);
    handle->baseOpts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), false, false);
    return ev::makeFunction([handle, withValue](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr);
        if (!ad) return ev::throwError(cerr);
        PackedCallBuffers packed;
        if (!packed.pack(callArgs, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
        GradOutputBuffers grads;
        grads.init(*ad, packed.lens);
        const double val = withValue ? ad->evalPrimal(packed.argSlots.data(), packed.lens.data()) : 0.0;
        ad->evalVjp(packed.argSlots.data(), packed.lens.data(), 1.0, grads.ptrs.data());
        ev::Persistent gJs(grads.toJsValue(*ad));
        if (!withValue) return gJs.get();
        ev::ObjectBuilder out;
        out.set("value", ev::fromDouble(val));
        out.set("grad", gJs.get());
        return out.get();
    }, 0);
}

Value js_adGrad(Value, std::span<const Value> args) { return makeGradClosure(args, false); }
Value js_adValueAndGrad(Value, std::span<const Value> args) { return makeGradClosure(args, true); }

Value js_adVjp(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.vjp: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    auto handle = std::make_shared<CachedAdHandle>();
    handle->src = std::move(src);
    handle->baseOpts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), false, false);
    return ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr);
        if (!ad) return ev::throwError(cerr);
        auto packed = std::make_shared<PackedCallBuffers>();
        if (!packed->pack(callArgs, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
        const double val = ad->evalPrimal(packed->argSlots.data(), packed->lens.data());
        ev::Persistent pbFn(ev::makeFunction([ad, packed](Value, std::span<const Value> pbArgs) -> Value {
            const double seed = pbArgs.empty() ? 1.0 : ev::toDouble(pbArgs[0]);
            GradOutputBuffers grads;
            grads.init(*ad, packed->lens);
            ad->evalVjp(packed->argSlots.data(), packed->lens.data(), seed, grads.ptrs.data());
            return grads.toJsValue(*ad);
        }, 1));
        ev::ObjectBuilder out;
        out.set("value", ev::fromDouble(val));
        out.set("pullback", pbFn.get());
        return out.get();
    }, 0);
}

Value js_adJvp(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.jvp: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    auto handle = std::make_shared<CachedAdHandle>();
    handle->src = std::move(src);
    handle->baseOpts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), false, false);
    return ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        if (callArgs.size() < 2) return ev::throwTypeError("bro.ad.jvp(fn): expects (primalsArray, tangentsArray)");
        bool okP = false, okT = false;
        auto pVals = readArrayArg(callArgs[0], okP);
        auto tVals = readArrayArg(callArgs[1], okT);
        if (!okP || !okT) return ev::throwTypeError("bro.ad.jvp(fn): primals and tangents must be arrays");
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(pVals), cerr);
        if (!ad) return ev::throwError(cerr);
        PackedCallBuffers packedP, packedT;
        if (!packedP.pack(pVals, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
        std::vector<JsParamKind> activeKinds;
        for (size_t pi : ad->activeParamIndices) activeKinds.push_back(ad->paramKinds[pi]);
        if (!packedT.pack(tVals, activeKinds, cerr)) return ev::throwTypeError(cerr);
        const double val = ad->evalPrimal(packedP.argSlots.data(), packedP.lens.data());
        const double tan = ad->evalJvp(packedP.argSlots.data(), packedP.lens.data(), packedT.argSlots.data());
        ev::ObjectBuilder out;
        out.set("value", ev::fromDouble(val));
        out.set("tangent", ev::fromDouble(tan));
        return out.get();
    }, 2);
}

Value js_adHvp(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.hvp: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    auto handle = std::make_shared<CachedAdHandle>();
    handle->src = std::move(src);
    handle->baseOpts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), true, false);
    return ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        if (callArgs.size() < 2) return ev::throwTypeError("bro.ad.hvp(fn): expects (primalsArray, tangentsArray)");
        bool okP = false, okT = false;
        auto pVals = readArrayArg(callArgs[0], okP);
        auto tVals = readArrayArg(callArgs[1], okT);
        if (!okP || !okT) return ev::throwTypeError("bro.ad.hvp(fn): primals and tangents must be arrays");
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(pVals), cerr);
        if (!ad) return ev::throwError(cerr);
        PackedCallBuffers packedP, packedT;
        if (!packedP.pack(pVals, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
        std::vector<JsParamKind> activeKinds;
        for (size_t pi : ad->activeParamIndices) activeKinds.push_back(ad->paramKinds[pi]);
        if (!packedT.pack(tVals, activeKinds, cerr)) return ev::throwTypeError(cerr);
        GradOutputBuffers grads, hvps;
        grads.init(*ad, packedP.lens);
        hvps.init(*ad, packedP.lens);
        ad->evalHvp(packedP.argSlots.data(), packedP.lens.data(), packedT.argSlots.data(),
                    grads.ptrs.data(), hvps.ptrs.data());
        return hvps.toJsValue(*ad);
    }, 2);
}

Value js_adVerify(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.verify: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    JsAdOptions opts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), false, true);
    auto compiled = compileJsAutodiff(src, opts);
    if (!compiled || !compiled->ok) {
        return ev::throwError(compiled ? compiled->error : "bro.ad.verify: compilation failed");
    }
    ev::ObjectBuilder out;
    out.set("ok", ev::fromBool(compiled->certificate.ok));
    out.set("dualityProven", ev::fromBool(compiled->certificate.dualityProven));
    out.set("nanSafe", ev::fromBool(compiled->certificate.nanSafe));
    out.set("raceFree", ev::fromBool(compiled->certificate.raceFree));
    out.set("queriesProven", ev::fromDouble(static_cast<double>(compiled->certificate.queriesProven)));
    out.set("dualityMethod", ev::fromUtf8(compiled->certificate.dualityMethod));
    out.set("nanMethod", ev::fromUtf8(compiled->certificate.nanMethod));
    out.set("smt2", ev::fromUtf8(compiled->certificate.smt2));
    out.set("diagnostic", ev::fromUtf8(compiled->certificate.diagnostic));
    out.set("revolveLoops", ev::fromDouble(static_cast<double>(compiled->revolveLoopsCheckpointed)));
    out.set("tapeAllocaBytes", ev::fromDouble(static_cast<double>(compiled->tapeAllocaBytes)));
    return out.get();
}

}  // namespace

Value makeBroAdValue() {
    ev::ObjectBuilder o;
    o.set("available", ev::fromBool(true));
    o.def("grad", 1, js_adGrad);
    o.def("valueAndGrad", 1, js_adValueAndGrad);
    o.def("jvp", 1, js_adJvp);
    o.def("vjp", 1, js_adVjp);
    o.def("hvp", 1, js_adHvp);
    o.def("verify", 1, js_adVerify);
    return o.get();
}

}  // namespace bro::bronze_host
