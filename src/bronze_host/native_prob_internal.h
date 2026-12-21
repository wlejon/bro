#pragma once
// Internal shared helpers for bro.prob (probabilistic inference, JIT Box-iLQR/MPC,
// NUTS, SVGD, full-rank Cholesky ADVI, and runtime auto-tuning).

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/native_ad_internal.h"
#include "embed/embed.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::prob_detail {

inline bool readDoubleVec(Value v, std::vector<double>& out) {
    out.clear();
    if (auto ta = ev::typedArrayInfo(v)) {
        out.resize(ta.elementCount);
        if (ta.elementKind == ev::elements::Float64) {
            if (ta.elementCount > 0) std::memcpy(out.data(), ta.data, ta.byteLength);
        } else if (ta.elementKind == ev::elements::Float32) {
            const float* fp = reinterpret_cast<const float*>(ta.data);
            for (uint32_t i = 0; i < ta.elementCount; ++i) out[i] = fp[i];
        } else {
            return false;
        }
        return true;
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) out.push_back(ev::toDouble(ev::getElement(arr.get(), i)));
    return true;
}

inline Value makeF64ArrayVal(const double* data, size_t count) {
    ev::Persistent ta(ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(count)));
    if (count > 0 && data) {
        ev::fillTypedArray(ta.get(), {reinterpret_cast<const uint8_t*>(data), count * sizeof(double)});
    }
    return ta.get();
}

inline Value makeF64ArrayVal(const std::vector<double>& v) {
    return makeF64ArrayVal(v.data(), v.size());
}

// Lower-triangular Cholesky decomposition A = L * L^T (row-major n x n).
// Returns false if A is not symmetric positive definite.
inline bool choleskyDecompose(const std::vector<double>& A, int n, std::vector<double>& L) {
    L.assign(static_cast<size_t>(n) * n, 0.0);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double sum = A[static_cast<size_t>(i) * n + j];
            for (int k = 0; k < j; ++k) {
                sum -= L[static_cast<size_t>(i) * n + k] * L[static_cast<size_t>(j) * n + k];
            }
            if (i == j) {
                if (!std::isfinite(sum) || sum <= 1e-12) return false;
                L[static_cast<size_t>(i) * n + j] = std::sqrt(sum);
            } else {
                L[static_cast<size_t>(i) * n + j] = sum / L[static_cast<size_t>(j) * n + j];
            }
        }
    }
    return true;
}

inline void choleskySolve(const std::vector<double>& L, const std::vector<double>& b, int n,
                          std::vector<double>& x) {
    std::vector<double> y(n, 0.0);
    for (int i = 0; i < n; ++i) {
        double s = b[i];
        for (int k = 0; k < i; ++k) s -= L[static_cast<size_t>(i) * n + k] * y[k];
        y[i] = s / L[static_cast<size_t>(i) * n + i];
    }
    x.assign(n, 0.0);
    for (int i = n - 1; i >= 0; --i) {
        double s = y[i];
        for (int k = i + 1; k < n; ++k) s -= L[static_cast<size_t>(k) * n + i] * x[k];
        x[i] = s / L[static_cast<size_t>(i) * n + i];
    }
}

// Unified scalar log-probability + gradient evaluator:
// Automatically compiles pure numeric JS `logProb(q)` functions into zero-marshaling
// native JIT machine code via `tryCompileJsAdFunction`, and seamlessly falls back to
// JS callbacks returning `{ value, grad }` for arbitrary closures.
struct ProbLogProbEval {
    ev::Persistent jsFn;
    std::shared_ptr<bronze::autodiff::CompiledJsAd> jitAd;
    bool usedJitAd = false;

    explicit ProbLogProbEval(Value fnVal) : jsFn(fnVal) {
        bronze::autodiff::JsAdOptions opts;
        opts.paramKinds = {bronze::autodiff::JsParamKind::Float64Array};
        opts.nanSafe = true;
        std::string err;
        auto compiled = tryCompileJsAdFunction(fnVal, opts, err);
        if (compiled && compiled->ok && !compiled->isVectorOutput &&
            compiled->paramKinds.size() == 1 &&
            compiled->paramKinds[0] == bronze::autodiff::JsParamKind::Float64Array &&
            compiled->activeParamIndices.size() == 1) {
            jitAd = std::move(compiled);
            usedJitAd = true;
        }
    }

    bool eval(const std::vector<double>& q, double& outVal, std::vector<double>& outGrad) const {
        const size_t D = q.size();
        if (jitAd) {
            outGrad.assign(D, 0.0);
            uint64_t argSlot = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(q.data()));
            int32_t lenSlot = static_cast<int32_t>(D);
            void* gradPtr = outGrad.data();
            outVal = jitAd->evalPrimal(&argSlot, &lenSlot);
            jitAd->evalVjp(&argSlot, &lenSlot, 1.0, &gradPtr);
            return true;
        }
        ev::Persistent qJs(makeF64ArrayVal(q));
        Value arg[1] = {qJs.get()};
        ev::CallResult r = ev::call(jsFn.get(), ev::undefined(), arg);
        if (r.thrown) { ev::throwValue(r.value); return false; }  // the caller's own throw propagates
        if (!ev::isObject(r.value)) return false;
        ev::Persistent res(r.value);
        Value vV = ev::getProperty(res.get(), "value");
        Value gV = ev::getProperty(res.get(), "grad");
        if (!ev::isNumber(vV)) return false;
        outVal = ev::toDouble(vV);
        if (ev::isNumber(gV)) {
            outGrad.assign(1, ev::toDouble(gV));
            return outGrad.size() == D;
        }
        return readDoubleVec(gV, outGrad) && outGrad.size() == D;
    }

    bool evalBatch(const std::vector<double>& flatQ, size_t M, size_t D,
                   std::vector<double>& valsOut, std::vector<double>& gradsOut) const {
        valsOut.assign(M, 0.0);
        gradsOut.assign(M * D, 0.0);
        if (jitAd) {
            jitAd->evalBatchF64Array(flatQ.data(), M, D, valsOut.data(), gradsOut.data());
            return true;
        }
        std::vector<double> q(D), g(D);
        for (size_t m = 0; m < M; ++m) {
            std::memcpy(q.data(), flatQ.data() + m * D, D * sizeof(double));
            if (!eval(q, valsOut[m], g)) return false;
            std::memcpy(gradsOut.data() + m * D, g.data(), D * sizeof(double));
        }
        return true;
    }
};

struct IlqrSolveConfig {
    int maxIters = 30;
    double fdEps = 1e-4;
    bool hasBounds = false;
    std::vector<double> uMin;
    std::vector<double> uMax;
};

struct IlqrSolveResult {
    bool ok = false;
    std::vector<std::vector<double>> X;
    std::vector<std::vector<double>> U;
    double initialCost = 0.0;
    double finalCost = 0.0;
    int iterations = 0;
};

// Implemented in native_prob_control.cpp:
bool solveBoxStep(const std::vector<double>& Quu, const std::vector<double>& Qu,
                  const std::vector<double>& Qux, const std::vector<double>& uCur,
                  const IlqrSolveConfig& cfg, int nx, int nu,
                  std::vector<double>& kOut, std::vector<double>& KOut);
void parseBoundsAndOpts(Value optsVal, int nu, IlqrSolveConfig& cfg);
Value buildIlqrResultJs(const IlqrSolveResult& r, bool usedJitAd, bool includeAction);
Value js_probIlqr(Value, std::span<const Value> args);
Value js_probCreateMpc(Value, std::span<const Value> args);

// Implemented in native_prob_world_mpc.cpp:
Value js_probCreateMpcFromWorld(Value, std::span<const Value> args);

// Implemented in native_prob_shac.cpp:
Value js_probCreateShacTrainer(Value, std::span<const Value> args);

}  // namespace bro::bronze_host::prob_detail
