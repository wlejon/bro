// native_vision.cpp — `__bro_native.vision`: the compute js/vision_wildlife.js
// hands to C++. Plain arithmetic over typed arrays, no model: registered in
// every build, on the main thread and on each Worker's.
//
// dotRows is a crop's cosine similarity against every species prompt (the
// embeddings are L2-normalised, so a dot product). In JavaScript that was
// ~11 ms a crop against ~2000 prompts at 768 dims; here it is well under a
// millisecond, and the numbers are the JavaScript loop's bit for bit: each
// row's sum runs in float64 from i = 0 up, one product at a time. A float
// times a float is exact in a double, so a fused multiply-add (where the
// compiler contracts one) rounds the same as the separate add. The speed is
// from summing kRowBlock rows side by side (independent chains, one load of
// the query element for all of them) and from keeping a block of rows in
// cache across every query, never from reordering a sum.

#include "bronze_host/host_bro_namespaces.h"
#include "embed/embed_bind.h"
#include "embed/embed_typed_array.h"

#include <cstdint>
#include <span>
#include <vector>

namespace ev = bronze::embed;

namespace {

constexpr uint32_t kRowBlock = 8;

ev::Value visionDotRows(std::span<const float> queries,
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

void installVisionComputeApi(ev::Value nativeRoot) {
    ev::Persistent root(nativeRoot);
    ev::Value visionObj = ev::getProperty(root.get(), "vision");
    if (!ev::isObject(visionObj)) return;
    ev::bindNamespace(visionObj, "__bro_native.vision")
        .fn<&visionDotRows>("dotRows");
}

}  // namespace bro::bronze_host
