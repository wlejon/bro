// bro.ad: native differentiable JavaScript compiled via Bronze AST -> Brass MIR AD -> KernelJit.
// Exposes: grad, valueAndGrad, jvp, vjp, hvp, jacobian, hessian, compile, verify.
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/native_ad_internal.h"

#include "embed/embed.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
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

Value makeF64TypedArray(const double* data, size_t count) {
    ev::Persistent ta(ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(count)));
    if (count > 0 && data) {
        ev::fillTypedArray(ta.get(), {reinterpret_cast<const uint8_t*>(data), count * sizeof(double)});
    }
    return ta.get();
}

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
    Value ch = ev::getProperty(obj.get(), "compileHvp");
    if (ev::isBool(ch) && ev::toBool(ch)) opts.compileHvp = true;
    Value smt = ev::getProperty(obj.get(), "exportSmt2");
    if (ev::isBool(smt)) opts.exportSmt2 = ev::toBool(smt);
    Value pk = ev::getProperty(obj.get(), "paramKinds");
    if (ev::isObject(pk)) {
        ev::Persistent arr(pk);
        const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
        for (uint32_t i = 0; i < n; ++i) {
            std::string k = ev::toUtf8(ev::getElement(arr.get(), i));
            if (k == "out:f64[]" || k == "OutFloat64Array") opts.paramKinds.push_back(JsParamKind::OutFloat64Array);
            else if (k == "f64[]" || k == "Float64Array") opts.paramKinds.push_back(JsParamKind::Float64Array);
            else if (k == "f32[]" || k == "Float32Array") opts.paramKinds.push_back(JsParamKind::Float32Array);
            else if (k == "i32" || k == "int") opts.paramKinds.push_back(JsParamKind::Int32);
            else opts.paramKinds.push_back(JsParamKind::ScalarF64);
        }
    }
    return opts;
}

bool readNumericVector(Value v, std::vector<double>& out) {
    if (auto ta = ev::typedArrayInfo(v)) {
        out.resize(ta.elementCount);
        if (ta.elementKind == ev::elements::Float64) {
            if (ta.elementCount > 0) std::memcpy(out.data(), ta.data, ta.byteLength);
            return true;
        }
        if (ta.elementKind == ev::elements::Float32) {
            const auto* f = reinterpret_cast<const float*>(ta.data);
            for (size_t i = 0; i < ta.elementCount; ++i) out[i] = static_cast<double>(f[i]);
            return true;
        }
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent obj(v);
    Value lenV = ev::getProperty(obj.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.resize(n);
    for (uint32_t i = 0; i < n; ++i) out[i] = ev::toDouble(ev::getElement(obj.get(), i));
    return true;
}

std::vector<JsParamKind> inferKindsFromArgs(std::span<const Value> callArgs) {
    std::vector<JsParamKind> kinds;
    kinds.reserve(callArgs.size());
    for (Value v : callArgs) {
        if (auto ta = ev::typedArrayInfo(v)) {
            if (ta.elementKind == ev::elements::Float32) kinds.push_back(JsParamKind::Float32Array);
            else kinds.push_back(JsParamKind::Float64Array);
        } else if (ev::isObject(v)) {
            ev::Persistent obj(v);
            if (ev::isNumber(ev::getProperty(obj.get(), "length"))) {
                kinds.push_back(JsParamKind::Float64Array);
            } else {
                kinds.push_back(JsParamKind::ScalarF64);
            }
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

    std::shared_ptr<CompiledJsAd> getOrCompile(const std::vector<JsParamKind>& kinds, std::string& errOut,
                                               bool forceHvp = false, bool forceVerify = false) {
        JsAdOptions o = baseOpts;
        if (o.paramKinds.empty()) o.paramKinds = kinds;
        if (forceHvp) o.compileHvp = true;
        if (forceVerify) o.verify = true;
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
            } else if (kinds[i] == JsParamKind::Float64Array || kinds[i] == JsParamKind::OutFloat64Array) {
                if (!readNumericVector(jsArgs[i], f64Copies[i])) {
                    errOut = "bro.ad: argument " + std::to_string(i) + " must be a Float64Array or numeric Array";
                    return false;
                }
                argSlots[i] = reinterpret_cast<uint64_t>(f64Copies[i].data());
                lens[i] = static_cast<int32_t>(f64Copies[i].size());
            } else if (kinds[i] == JsParamKind::Float32Array) {
                auto ta = ev::typedArrayInfo(jsArgs[i]);
                if (ta && ta.elementKind == ev::elements::Float32) {
                    f32Copies[i].resize(ta.elementCount);
                    if (ta.elementCount > 0) std::memcpy(f32Copies[i].data(), ta.data, ta.byteLength);
                } else {
                    std::vector<double> tmp;
                    if (!readNumericVector(jsArgs[i], tmp)) {
                        errOut = "bro.ad: argument " + std::to_string(i) + " must be a Float32Array or numeric Array";
                        return false;
                    }
                    f32Copies[i].resize(tmp.size());
                    for (size_t j = 0; j < tmp.size(); ++j) f32Copies[i][j] = static_cast<float>(tmp[j]);
                }
                argSlots[i] = reinterpret_cast<uint64_t>(f32Copies[i].data());
                lens[i] = static_cast<int32_t>(f32Copies[i].size());
            }
        }
        return true;
    }

    void writeBackOutParam(std::span<const Value> jsArgs, const CompiledJsAd& ad) const {
        if (ad.outParamIndex >= jsArgs.size()) return;
        const size_t oi = ad.outParamIndex;
        if (auto ta = ev::typedArrayInfo(jsArgs[oi]); ta && ta.elementKind == ev::elements::Float64) {
            if (!f64Copies[oi].empty()) {
                ev::fillTypedArray(jsArgs[oi], {reinterpret_cast<const uint8_t*>(f64Copies[oi].data()),
                                                f64Copies[oi].size() * sizeof(double)});
            }
        }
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
            if (kind == JsParamKind::Float64Array) return makeF64TypedArray(f64Bufs[k].data(), f64Bufs[k].size());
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

size_t resolveOutDim(const CompiledJsAd& ad, const std::vector<int32_t>& lens) {
    if (!ad.isVectorOutput) return 1;
    if (ad.fixedOutputDim > 0) return ad.fixedOutputDim;
    if (ad.outParamIndex < lens.size()) return static_cast<size_t>(std::max<int32_t>(lens[ad.outParamIndex], 0));
    return 0;
}

Value evalJacobianResult(const std::shared_ptr<CompiledJsAd>& ad, std::span<const Value> callArgs) {
    std::string cerr;
    PackedCallBuffers packed;
    if (!packed.pack(callArgs, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
    const size_t M = resolveOutDim(*ad, packed.lens);
    std::vector<double> outVal, jac;
    ad->evalJacobian(packed.argSlots.data(), packed.lens.data(), M, outVal, jac);
    if (ad->outParamIndex < callArgs.size()) {
        // Sync outVal from written outParam buffer
        outVal = packed.f64Copies[ad->outParamIndex];
        packed.writeBackOutParam(callArgs, *ad);
    }
    const size_t N = M > 0 ? (jac.size() / M) : 0;

    // Split per-active-param blocks `(M x dim_k)` for ergonomic control/dynamics use `[A, B]`
    ev::Persistent blocks(ev::makeArray(static_cast<uint32_t>(ad->activeParamIndices.size())));
    size_t colOff = 0;
    for (size_t k = 0; k < ad->activeParamIndices.size(); ++k) {
        const size_t pi = ad->activeParamIndices[k];
        const size_t dk = (ad->paramKinds[pi] == JsParamKind::ScalarF64)
                              ? 1
                              : static_cast<size_t>(std::max<int32_t>(packed.lens[pi], 0));
        std::vector<double> blk(M * dk, 0.0);
        for (size_t r = 0; r < M; ++r) {
            for (size_t c = 0; c < dk; ++c) blk[r * dk + c] = jac[r * N + colOff + c];
        }
        ev::Persistent blkTa(makeF64TypedArray(blk.data(), blk.size()));
        blocks.set(ev::setElement(blocks.get(), static_cast<uint32_t>(k), blkTa.get()));
        colOff += dk;
    }

    ev::Persistent valJs(makeF64TypedArray(outVal.data(), outVal.size()));
    ev::Persistent jacJs(makeF64TypedArray(jac.data(), jac.size()));
    ev::ObjectBuilder out;
    out.set("value", valJs.get());
    out.set("jacobian", jacJs.get());
    out.set("rows", ev::fromDouble(static_cast<double>(M)));
    out.set("cols", ev::fromDouble(static_cast<double>(N)));
    out.set("blocks", blocks.get());
    return out.get();
}

Value evalHessianResult(const std::shared_ptr<CompiledJsAd>& ad, std::span<const Value> callArgs) {
    if (ad->isVectorOutput) return ev::throwTypeError("bro.ad.hessian: requires a scalar-output function");
    std::string cerr;
    PackedCallBuffers packed;
    if (!packed.pack(callArgs, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
    std::vector<double> grad, hess;
    const double val = ad->evalHessian(packed.argSlots.data(), packed.lens.data(), grad, hess);
    ev::Persistent gJs(makeF64TypedArray(grad.data(), grad.size()));
    ev::Persistent hJs(makeF64TypedArray(hess.data(), hess.size()));
    ev::ObjectBuilder out;
    out.set("value", ev::fromDouble(val));
    out.set("grad", gJs.get());
    out.set("hessian", hJs.get());
    out.set("dim", ev::fromDouble(static_cast<double>(grad.size())));
    return out.get();
}

Value evalCertObject(const CompiledJsAd& ad) {
    ev::ObjectBuilder out;
    out.set("ok", ev::fromBool(ad.certificate.ok));
    out.set("dualityProven", ev::fromBool(ad.certificate.dualityProven));
    out.set("nanSafe", ev::fromBool(ad.certificate.nanSafe));
    out.set("raceFree", ev::fromBool(ad.certificate.raceFree));
    out.set("queriesProven", ev::fromDouble(static_cast<double>(ad.certificate.queriesProven)));
    out.set("dualityMethod", ev::fromUtf8(ad.certificate.dualityMethod));
    out.set("nanMethod", ev::fromUtf8(ad.certificate.nanMethod));
    out.set("smt2", ev::fromUtf8(ad.certificate.smt2));
    out.set("diagnostic", ev::fromUtf8(ad.certificate.diagnostic));
    out.set("revolveLoops", ev::fromDouble(static_cast<double>(ad.revolveLoopsCheckpointed)));
    out.set("tapeAllocaBytes", ev::fromDouble(static_cast<double>(ad.tapeAllocaBytes)));
    return out.get();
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
        if (ad->isVectorOutput) return ev::throwTypeError("bro.ad.grad: use bro.ad.jacobian or bro.ad.vjp for vector-output functions");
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
        if (!ad->isVectorOutput) {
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
        }
        const size_t M = resolveOutDim(*ad, packed->lens);
        std::vector<double> outVal(M, 0.0);
        ad->evalPrimalVec(packed->argSlots.data(), packed->lens.data(), outVal.data());
        if (ad->outParamIndex < callArgs.size()) {
            outVal = packed->f64Copies[ad->outParamIndex];
            packed->writeBackOutParam(callArgs, *ad);
        }
        ev::Persistent valJs(makeF64TypedArray(outVal.data(), outVal.size()));
        ev::Persistent pbFn(ev::makeFunction([ad, packed, M](Value, std::span<const Value> pbArgs) -> Value {
            std::vector<double> cot(M, 1.0);
            if (!pbArgs.empty()) {
                if (!readNumericVector(pbArgs[0], cot) || cot.size() != M) {
                    return ev::throwTypeError("bro.ad.vjp pullback: cotangent must be numeric vector of length " + std::to_string(M));
                }
            }
            GradOutputBuffers grads;
            grads.init(*ad, packed->lens);
            ad->evalVjpVec(packed->argSlots.data(), packed->lens.data(), cot.data(), grads.ptrs.data());
            return grads.toJsValue(*ad);
        }, 1));
        ev::ObjectBuilder out;
        out.set("value", valJs.get());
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
        if (!ad->isVectorOutput) {
            const double val = ad->evalPrimal(packedP.argSlots.data(), packedP.lens.data());
            const double tan = ad->evalJvp(packedP.argSlots.data(), packedP.lens.data(), packedT.argSlots.data());
            ev::ObjectBuilder out;
            out.set("value", ev::fromDouble(val));
            out.set("tangent", ev::fromDouble(tan));
            return out.get();
        }
        const size_t M = resolveOutDim(*ad, packedP.lens);
        std::vector<double> outVal(M, 0.0), dOut(M, 0.0);
        ad->evalPrimalVec(packedP.argSlots.data(), packedP.lens.data(), outVal.data());
        if (ad->outParamIndex < pVals.size()) outVal = packedP.f64Copies[ad->outParamIndex];
        ad->evalJvpVec(packedP.argSlots.data(), packedP.lens.data(), packedT.argSlots.data(), dOut.data());
        ev::Persistent valJs(makeF64TypedArray(outVal.data(), outVal.size()));
        ev::Persistent tanJs(makeF64TypedArray(dOut.data(), dOut.size()));
        ev::ObjectBuilder out;
        out.set("value", valJs.get());
        out.set("tangent", tanJs.get());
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
        auto ad = handle->getOrCompile(inferKindsFromArgs(pVals), cerr, true);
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

Value js_adJacobian(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.jacobian: expects (fn, opts?)");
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
        return evalJacobianResult(ad, callArgs);
    }, 0);
}

Value js_adHessian(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.hessian: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    auto handle = std::make_shared<CachedAdHandle>();
    handle->src = std::move(src);
    handle->baseOpts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), true, false);
    return ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr, true);
        if (!ad) return ev::throwError(cerr);
        return evalHessianResult(ad, callArgs);
    }, 0);
}

Value js_adCompile(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.ad.compile: expects (fn, opts?)");
    std::string err;
    std::string src = extractFnSource(args[0], err);
    if (!err.empty()) return ev::throwTypeError(err);
    auto handle = std::make_shared<CachedAdHandle>();
    handle->src = std::move(src);
    handle->baseOpts = parseAdOpts(args.size() >= 2 ? args[1] : ev::undefined(), true, false);

    ev::ObjectBuilder o;
    o.set("eval", ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr);
        if (!ad) return ev::throwError(cerr);
        PackedCallBuffers packed;
        if (!packed.pack(callArgs, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
        if (!ad->isVectorOutput) return ev::fromDouble(ad->evalPrimal(packed.argSlots.data(), packed.lens.data()));
        const size_t M = resolveOutDim(*ad, packed.lens);
        std::vector<double> outVal(M, 0.0);
        ad->evalPrimalVec(packed.argSlots.data(), packed.lens.data(), outVal.data());
        if (ad->outParamIndex < callArgs.size()) {
            outVal = packed.f64Copies[ad->outParamIndex];
            packed.writeBackOutParam(callArgs, *ad);
        }
        return makeF64TypedArray(outVal.data(), outVal.size());
    }, 0));
    o.set("valueAndGrad", ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr);
        if (!ad) return ev::throwError(cerr);
        PackedCallBuffers packed;
        if (!packed.pack(callArgs, ad->paramKinds, cerr)) return ev::throwTypeError(cerr);
        GradOutputBuffers grads;
        grads.init(*ad, packed.lens);
        const double val = ad->evalPrimal(packed.argSlots.data(), packed.lens.data());
        ad->evalVjp(packed.argSlots.data(), packed.lens.data(), 1.0, grads.ptrs.data());
        ev::Persistent gJs(grads.toJsValue(*ad));
        ev::ObjectBuilder r;
        r.set("value", ev::fromDouble(val));
        r.set("grad", gJs.get());
        return r.get();
    }, 0));
    o.set("jacobian", ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr);
        if (!ad) return ev::throwError(cerr);
        return evalJacobianResult(ad, callArgs);
    }, 0));
    o.set("hessian", ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(inferKindsFromArgs(callArgs), cerr, true);
        if (!ad) return ev::throwError(cerr);
        return evalHessianResult(ad, callArgs);
    }, 0));
    o.set("batchValueAndGrad", ev::makeFunction([handle](Value, std::span<const Value> callArgs) -> Value {
        if (callArgs.size() < 3) return ev::throwTypeError("CompiledAd.batchValueAndGrad: expects (flatF64, batchSize, dim)");
        std::vector<double> flat;
        if (!readNumericVector(callArgs[0], flat)) return ev::throwTypeError("batchValueAndGrad: invalid input buffer");
        const size_t B = static_cast<size_t>(std::max(0.0, ev::toDouble(callArgs[1])));
        const size_t D = static_cast<size_t>(std::max(0.0, ev::toDouble(callArgs[2])));
        if (flat.size() < B * D) return ev::throwTypeError("batchValueAndGrad: buffer smaller than batchSize * dim");
        std::string cerr;
        auto ad = handle->getOrCompile({JsParamKind::Float64Array}, cerr);
        if (!ad) return ev::throwError(cerr);
        if (ad->isVectorOutput || ad->paramKinds.size() != 1 || ad->paramKinds[0] != JsParamKind::Float64Array) {
            return ev::throwTypeError("batchValueAndGrad: requires scalar function taking a single f64[] parameter");
        }
        std::vector<double> vals(B, 0.0), grads(B * D, 0.0);
        ad->evalBatchF64Array(flat.data(), B, D, vals.data(), grads.data());
        ev::Persistent vJs(makeF64TypedArray(vals.data(), vals.size()));
        ev::Persistent gJs(makeF64TypedArray(grads.data(), grads.size()));
        ev::ObjectBuilder r;
        r.set("values", vJs.get());
        r.set("grads", gJs.get());
        return r.get();
    }, 3));
    o.set("verify", ev::makeFunction([handle](Value, std::span<const Value>) -> Value {
        std::string cerr;
        auto ad = handle->getOrCompile(handle->baseOpts.paramKinds, cerr, false, true);
        if (!ad) return ev::throwError(cerr);
        return evalCertObject(*ad);
    }, 0));
    return o.get();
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
    return evalCertObject(*compiled);
}

}  // namespace

std::shared_ptr<bronze::autodiff::CompiledJsAd> tryCompileJsAdFunction(
    bronze::Value fnVal,
    const bronze::autodiff::JsAdOptions& opts,
    std::string& errOut) {
    std::string src = extractFnSource(fnVal, errOut);
    if (!errOut.empty()) return nullptr;
    auto compiled = compileJsAutodiff(src, opts);
    if (!compiled || !compiled->ok) {
        errOut = compiled ? compiled->error : "bro.ad: compilation failed";
        return nullptr;
    }
    return compiled;
}

Value makeBroAdValue() {
    ev::ObjectBuilder o;
    o.set("available", ev::fromBool(true));
    o.def("grad", 1, js_adGrad);
    o.def("valueAndGrad", 1, js_adValueAndGrad);
    o.def("jvp", 1, js_adJvp);
    o.def("vjp", 1, js_adVjp);
    o.def("hvp", 1, js_adHvp);
    o.def("jacobian", 1, js_adJacobian);
    o.def("hessian", 1, js_adHessian);
    o.def("compile", 1, js_adCompile);
    o.def("verify", 1, js_adVerify);
    return o.get();
}

}  // namespace bro::bronze_host
