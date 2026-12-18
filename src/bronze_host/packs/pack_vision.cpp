// Optional capability pack: vision (brovisionml, host_vision_*, bro.vision,
// bro.vision.wildlife, and __host.visionProbe).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_vision.h"
#include "engine/engine.h"

#include <brovisionml/api.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern "C" {
void bro_vision_wildlife_main();
void bro_vision_wildlife_bursts_main();
}

namespace bro::bronze_host {

namespace {

void installVisionWildlife() {
    bronze::embed::runEntry(bro_vision_wildlife_main);
    bronze::embed::runEntry(bro_vision_wildlife_bursts_main);
    adoptGlobalProperty("__bro_vision_wildlife");
    mountOnNamespace("vision", "wildlife", "__bro_vision_wildlife");
}

void installVisionWildlifeRealm(engine::Engine*) { installVisionWildlife(); }

namespace ev = bronze::embed;
using bronze::Value;

struct VisionProbeJob {
    int w = 0;
    int h = 0;
    double holdMs = 0.0;
    std::string fail;
    std::string kind = "gray";
    bool invert = false;
    std::thread::id caller;
    bool onWorker = false;
    std::vector<float> plane;
};

int g_visionProbeKey = 0;

Value visionProbeBitmap(const VisionProbeJob& j, float& lo, float& hi) {
    const std::size_t n = static_cast<std::size_t>(j.w) * j.h;
    lo = 0.0f;
    hi = 1.0f;
    if (j.kind == "unit") return visionBitmapGrayUnit(j.plane, j.w, j.h, j.invert);
    if (j.kind == "rgba" || j.kind == "rgb") {
        const int ch = j.kind == "rgba" ? 4 : 3;
        std::vector<uint8_t> px(n * ch);
        for (std::size_t i = 0; i < n; ++i) {
            const auto g = static_cast<uint8_t>(std::lround(j.plane[i] * 255.0f));
            for (int c = 0; c < ch; ++c) px[i * ch + c] = g;
            if (ch == 4) px[i * 4 + 3] = 128;
        }
        return ch == 4 ? visionBitmapRGBA(px.data(), j.w, j.h)
                       : visionBitmapRGB(px.data(), j.w, j.h);
    }
    if (j.kind == "mask") {
        std::vector<uint8_t> m(n);
        for (std::size_t i = 0; i < n; ++i) m[i] = j.plane[i] >= 0.5f ? 1 : 0;
        return visionBitmapMask(m.data(), j.w, j.h, 30, 144, 255);
    }
    if (j.kind == "normals") {
        std::vector<float> nchw(n * 3, 0.0f);
        for (std::size_t i = 0; i < n; ++i) nchw[2 * n + i] = 1.0f;
        return visionBitmapNormals(nchw, j.w, j.h);
    }
    if (j.kind == "segments") {
        return visionBitmapSegments({0.0f}, {0.0f}, {static_cast<float>(j.w - 1)},
                                    {static_cast<float>(j.h - 1)}, j.w, j.h);
    }
    return visionBitmapGrayNormalized(j.plane, j.w, j.h, j.invert, lo, hi);
}

Value visionProbePackImpl(Value, std::span<const Value> a) {
    if (a.size() < 2 || !ev::isNumber(a[0]) || !ev::isNumber(a[1])) {
        return ev::throwTypeError("__host.visionProbe(width, height, opts?)");
    }
    auto job = std::make_shared<VisionProbeJob>();
    job->w = satCast<int>(ev::toDouble(a[0]));
    job->h = satCast<int>(ev::toDouble(a[1]));
    if (job->w <= 0 || job->h <= 0) return ev::throwTypeError("__host.visionProbe: empty size");
    job->caller = std::this_thread::get_id();

    ev::Persistent opts(a.size() > 2 ? a[2] : ev::undefined());
    if (ev::isObject(opts.get())) {
        Value v = ev::getProperty(opts.get(), "holdMs");
        if (ev::isNumber(v)) job->holdMs = ev::toDouble(v);
        v = ev::getProperty(opts.get(), "fail");
        if (ev::isString(v)) job->fail = ev::toUtf8(v);
        v = ev::getProperty(opts.get(), "kind");
        if (ev::isString(v)) job->kind = ev::toUtf8(v);
        v = ev::getProperty(opts.get(), "invert");
        job->invert = !ev::isUndefined(v) && ev::toBool(v);
    }

    if (!visionMarkBusy(&g_visionProbeKey)) {
        return ev::throwError("visionProbe: an operation is already in flight on this model");
    }
    Value onDone = visionOnDone(opts.get());

    auto compute = [job](const std::atomic<bool>& cancel) {
        job->onWorker = std::this_thread::get_id() != job->caller;
        const auto until = std::chrono::steady_clock::now() +
                           std::chrono::microseconds(static_cast<int64_t>(job->holdMs * 1000.0));
        while (job->holdMs > 0.0 && std::chrono::steady_clock::now() < until &&
               !cancel.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!job->fail.empty()) throw std::runtime_error(job->fail);
        const std::size_t n = static_cast<std::size_t>(job->w) * job->h;
        job->plane.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            job->plane[i] = n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0f;
        }
    };
    auto build = [job]() -> Value {
        float lo = 0.0f, hi = 1.0f;
        ev::Persistent bmp(visionProbeBitmap(*job, lo, hi));
        ObjectBuilder res;
        res.set("width", ev::fromDouble(job->w));
        res.set("height", ev::fromDouble(job->h));
        {
            ev::Persistent p(ev::createTypedArray(ev::elements::Float32,
                                                  static_cast<uint32_t>(job->plane.size())));
            ev::fillTypedArray(p.get(),
                               {reinterpret_cast<const uint8_t*>(job->plane.data()),
                                job->plane.size() * sizeof(float)});
            res.set("plane", p.get());
        }
        res.set("min", ev::fromDouble(lo));
        res.set("max", ev::fromDouble(hi));
        res.set("onWorker", ev::fromBool(job->onWorker));
        res.set("image", bmp.get());
        return res.get();
    };
    auto release = []() { visionClearBusy(&g_visionProbeKey); };
    return runVisionOp(onDone, ev::undefined(), std::move(compute), std::move(build),
                       std::move(release));
}

void attachVisionEngine(engine::Engine& engine) {
    setPathResolverOnce<&brovisionml::api::setPathResolver, &resolveHostAssetPath>();
    setVisionProbeHook(&visionProbePackImpl);
    engine.addFramePump([] { tickVisionJobs(); });
    engine.addShutdownHook([] { shutdownVisionJobs(); });
}

void installVisionRealm(engine::Engine*) {
    setPathResolverOnce<&brovisionml::api::setPathResolver, &resolveHostAssetPath>();
    setVisionProbeHook(&visionProbePackImpl);
    ensureTensorApi();
    brovisionml::api::installVision();
    installVisionHostOps(nullptr);
    deferVisionWildlifeMember();
}

void installVisionWorker() {
    setPathResolverOnce<&brovisionml::api::setPathResolver, &resolveHostAssetPath>();
    setVisionProbeHook(&visionProbePackImpl);
    brovisionml::api::installVision();
    installVisionHostOps(nullptr);
    installVisionWildlife();
}

void tickVisionWorker() { tickVisionJobs(); }
void shutdownVisionWorker() { shutdownVisionJobs(); }
void shutdownVisionReload() { shutdownVisionJobs(); }

const PackExtension* visionExtension() {
    static const PackExtension kExt{
        .name = "vision",
        .onEngineAttach = &attachVisionEngine,
        .installRealm = &installVisionRealm,
        .installSecondary = &installVisionWildlifeRealm,
        .installWorker = &installVisionWorker,
        .tickWorker = &tickVisionWorker,
        .shutdownWorker = &shutdownVisionWorker,
        .shutdownForReload = &shutdownVisionReload,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(vision, bro::bronze_host::visionExtension)
