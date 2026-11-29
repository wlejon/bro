// bro.math.dotRows(queries, rows, dim) (docs/math-api.js): every query row's
// dot product with every row of a matrix, the cosine similarities of
// L2-normalised embeddings (bro.vision.wildlife scores a crop against ~2000
// species prompts at 768 dims with it, well under a millisecond). On bro.math
// in the main realm and every Worker's.
//
// Each sum runs in float64 from i = 0 up, one product at a time, so the
// answer is what the plain JavaScript loop gives. The speed is from summing
// kRowBlock rows side by side (independent chains, one load of the query
// element for all of them) and from keeping a block of rows in cache across
// every query.

#include "bronze_host/host_bro_namespaces.h"
#include "embed/embed_bind.h"
#include "embed/embed_typed_array.h"

#include <cstdint>
#include <span>
#include <vector>

namespace ev = bronze::embed;

namespace {

constexpr uint32_t kRowBlock = 8;

ev::Value dotRows(std::span<const float> queries,
                        std::span<const float> rows,
                        int32_t dim) {
    if (dim < 1 || queries.empty() || rows.empty() ||
        queries.size() % static_cast<size_t>(dim) != 0 ||
        rows.size() % static_cast<size_t>(dim) != 0) {
        return ev::createTypedArray(ev::elements::Float32, 0);
    }
    const uint32_t d = static_cast<uint32_t>(dim);
    const uint32_t nq = static_cast<uint32_t>(queries.size() / d);
    const uint32_t nr = static_cast<uint32_t>(rows.size() / d);
    const uint64_t count = static_cast<uint64_t>(nq) * nr;
    if (count > UINT32_MAX) {
        return ev::createTypedArray(ev::elements::Float32, 0);
    }

    std::vector<float> res(static_cast<size_t>(count));
    const float* qPtr = queries.data();
    const float* rPtr = rows.data();

    uint32_t r0 = 0;
    for (; r0 + kRowBlock <= nr; r0 += kRowBlock) {
        const float* blk = rPtr + static_cast<size_t>(r0) * d;
        for (uint32_t q = 0; q < nq; q++) {
            const float* qv = qPtr + static_cast<size_t>(q) * d;
            double acc[kRowBlock] = {};
            for (uint32_t i = 0; i < d; i++) {
                const double e = qv[i];
                for (uint32_t k = 0; k < kRowBlock; k++) {
                    acc[k] += e * static_cast<double>(blk[static_cast<size_t>(k) * d + i]);
                }
            }
            float* o = res.data() + static_cast<size_t>(q) * nr + r0;
            for (uint32_t k = 0; k < kRowBlock; k++) o[k] = static_cast<float>(acc[k]);
        }
    }
    for (; r0 < nr; r0++) {
        const float* row = rPtr + static_cast<size_t>(r0) * d;
        for (uint32_t q = 0; q < nq; q++) {
            const float* qv = qPtr + static_cast<size_t>(q) * d;
            double acc = 0;
            for (uint32_t i = 0; i < d; i++) {
                acc += static_cast<double>(qv[i]) * static_cast<double>(row[i]);
            }
            res[static_cast<size_t>(q) * nr + r0] = static_cast<float>(acc);
        }
    }

    ev::Value arr = ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(count));
    ev::fillTypedArray(arr, {reinterpret_cast<const uint8_t*>(res.data()), res.size() * sizeof(float)});
    return arr;
}

}  // namespace

namespace bro::bronze_host {

void installMathDotRows(ev::Value mathObj) {
    ev::bindNamespace(mathObj, "bro.math").fn<&dotRows>("dotRows");
}

}  // namespace bro::bronze_host
