// perf.* for the 3D scene's measurement hygiene (docs/headless.md "Shader
// A/B" and "Settling a scene"): a second set of the scene's shaders measured
// against the first frame by frame in one process, the scene's settle state
// with a helper that runs frames on a held clock until it is settled, and a
// run of frames in motion measured (perf.measure).

#include "bronze_host/host_headless_internal.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_brokit.h"
#include "engine/engine.h"
#include "eye/eye_audit.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "scene/scene_renderer.h"
#include "util/log.h"

#include <json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr double kFrameMs = 1000.0 / 30.0;

// One frame of the headless clock, as advanceTime(1000 / 30) runs it.
void stepFrame(engine::Engine& engine) {
    engine.advanceTime(kFrameMs);
    pumpBrokitTicks();
    drainMicrotasksAndLocalFetches();
}

// The scene's clock held (bro.time.scale 0) while it lives: the scene's
// work goes on frame by frame, the wind, sway and drift do not.
struct HeldClock {
    engine::Engine& engine;
    double scale;
    bool held;
    HeldClock(engine::Engine& e, bool hold) : engine(e), scale(e.clock().scale()), held(hold) {
        if (held) engine.clock().setScale(0.0);
    }
    ~HeldClock() {
        if (held) engine.clock().setScale(scale);
    }
};

double optNumber(Value opts, const char* key, double fallback) {
    if (!ev::isObject(opts)) return fallback;
    const Value v = ev::getProperty(opts, key);
    return ev::isNumber(v) ? ev::toDouble(v) : fallback;
}

bool optBool(Value opts, const char* key, bool fallback) {
    if (!ev::isObject(opts)) return fallback;
    const Value v = ev::getProperty(opts, key);
    return ev::isUndefined(v) ? fallback : ev::toBool(v);
}

std::string optString(Value opts, const char* key) {
    if (!ev::isObject(opts)) return {};
    const Value v = ev::getProperty(opts, key);
    return ev::isString(v) ? ev::toUtf8(v) : std::string();
}


Value fromJson(const nlohmann::json& j) {
    ev::CallResult r = ev::parseJson(j.dump());
    return r.thrown ? ev::undefined() : r.value;
}

nlohmann::json summaryJson(const scene::SceneRenderer::ShaderSetSummary& s) {
    nlohmann::json j;
    j["dir"] = s.dir;
    j["sources"] = s.sources;
    j["shaders"] = s.shaders;
    j["differing"] = s.differing;
    j["pipelines"] = s.pipelines;
    j["twinned"] = s.twinned;
    j["failed"] = s.failed;
    return j;
}

std::string absoluteDir(const std::string& dir) {
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::absolute(dir, ec);
    std::string s = ec ? dir : p.generic_string();
    return s;
}

// A shader set as perf.loadShaderSet / compareShaders take it: a shader
// tree's directory, or { dir, sources: { name: source } }. False (with
// *error) when it is neither.
struct ShaderSetArg {
    std::string dir;
    std::unordered_map<std::string, std::string> sources;
};
bool shaderSetArg(Value v, ShaderSetArg& out, std::string* error) {
    if (ev::isString(v)) {
        out.dir = absoluteDir(ev::toUtf8(v));
        return true;
    }
    if (!ev::isObject(v)) {
        *error = "a shader set is a directory or { dir, sources }";
        return false;
    }
    ev::Persistent held(v);
    const std::string dir = optString(held.get(), "dir");
    if (!dir.empty()) out.dir = absoluteDir(dir);
    ev::Persistent src(ev::getProperty(held.get(), "sources"));
    if (ev::isUndefined(src.get())) return true;
    if (!ev::isObject(src.get())) {
        *error = "a shader set's sources are { name: source }";
        return false;
    }
    auto object = ev::globalValue("Object");
    if (!object.found) return true;
    ev::Persistent keysFn(ev::getProperty(object.value, "keys"));
    const Value arg = src.get();
    auto keys = ev::call(keysFn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
    if (keys.thrown) {
        *error = "a shader set's sources could not be read";
        return false;
    }
    ev::Persistent names(keys.value);
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(names.get(), "length")));
    for (uint32_t i = 0; i < n; ++i) {
        const std::string k = ev::toUtf8(ev::getElement(names.get(), i));
        const Value s = ev::getProperty(src.get(), k);
        if (!ev::isString(s)) {
            *error = "a shader set's source of '" + k + "' is not a string";
            return false;
        }
        out.sources[k] = ev::toUtf8(s);
    }
    return true;
}

struct Summary {
    double mean = 0, median = 0, min = 0;
};

Summary summarize(std::vector<double> v) {
    Summary s;
    if (v.empty()) return s;
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / static_cast<double>(v.size());
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    s.median = n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    s.min = v.front();
    return s;
}

nlohmann::json summaryOf(const std::vector<double>& v) {
    const Summary s = summarize(v);
    return {{"mean", s.mean}, {"median", s.median}, {"min", s.min}};
}

// B minus A over the pairs: the mean, the median, the mean's standard error
// and the mean as a share of A's mean (%).
nlohmann::json diffOf(const std::vector<double>& a, const std::vector<double>& b) {
    std::vector<double> d;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) d.push_back(b[i] - a[i]);
    const Summary s = summarize(d);
    double var = 0;
    for (double x : d) var += (x - s.mean) * (x - s.mean);
    const double n = static_cast<double>(d.size());
    const double se = n > 1 ? std::sqrt(var / (n - 1) / n) : 0.0;
    const double aMean = summarize(a).mean;
    return {{"ms", s.mean}, {"median", s.median}, {"se", se}, {"pct", aMean > 0 ? 100.0 * s.mean / aMean : 0.0}};
}

// The q-th quantile (0..1) of v, sorted, by the nearest rank.
double quantile(const std::vector<double>& sorted, double q) {
    if (sorted.empty()) return 0.0;
    const size_t i = static_cast<size_t>(std::ceil(q * static_cast<double>(sorted.size())));
    return sorted[std::min(sorted.size() - 1, i == 0 ? 0 : i - 1)];
}

// A run's distribution: { mean, median, p90, p99, max }.
nlohmann::json spreadOf(std::vector<double> v) {
    const double mean = summarize(v).mean;
    std::sort(v.begin(), v.end());
    return {{"mean", mean}, {"median", quantile(v, 0.5)}, {"p90", quantile(v, 0.9)},
            {"p99", quantile(v, 0.99)}, {"max", v.empty() ? 0.0 : v.back()}};
}

// The compute dispatches finished since the last take, by kernel (ms).
// The frame's kernels by label: those on the graphics queue, in the frame's
// length, and into `background` those run in the gap after it (a tile
// cache's production), which are not.
std::map<std::string, double> frameKernels(engine::Engine& engine, std::map<std::string, double>* background = nullptr) {
    std::map<std::string, double> out;
    render::VulkanContext* ctx = engine.vulkanContext();
    if (!ctx) return out;
    for (const render::ComputeTime& t : ctx->compute().takeTimes()) {
        if (!t.background) out[t.label] += t.ms;
        else if (background) (*background)[t.label] += t.ms;
    }
    return out;
}

// The frame's passes by name, the compute stream's prefixed "compute:".
std::map<std::string, double> framePasses(engine::Engine& engine) {
    std::vector<std::pair<std::string, double>> passes, compute;
    bool computed = false;
    std::map<std::string, double> out;
    if (!engine.gpuPasses(passes, compute, computed)) return out;
    for (const auto& [name, ms] : passes) out[name] += ms;
    if (computed)
        for (const auto& [name, ms] : compute)
            if (name != "start") out["compute:" + name] += ms;
    return out;
}

} // namespace

void installHeadlessScenePerf(engine::Engine& engine,
                              const std::function<void(const char*, uint32_t, ev::NativeFn)>& setPerfFn) {
    // perf.pendingWork(): the scene's settle state, [] once settled.
    setPerfFn("pendingWork", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            return fromJson(nlohmann::json(engine.scenePendingWork()));
        });
    // perf.drawCounts(): what the camera was sent, draw by draw, the most
    // triangles first; [] on the first call, which turns the counting on.
    setPerfFn("drawCounts", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            auto draws = engine.sceneDrawCounts();
            std::stable_sort(draws.begin(), draws.end(), [](const auto& a, const auto& b) {
                return a.instances * a.triangles > b.instances * b.triangles;
            });
            nlohmann::json out = nlohmann::json::array();
            for (const auto& d : draws)
                out.push_back({{"name", d.name}, {"level", d.level}, {"instances", d.instances},
                               {"each", d.triangles}, {"triangles", d.instances * d.triangles},
                               {"translucent", d.translucent}});
            return fromJson(out);
        });
    // perf.settle({ maxFrames, held, exposure, kinds }): frames until settled.
    setPerfFn("settle", 1,
        [&engine](Value, std::span<const Value> a) -> Value {
            const Value opts = a.empty() ? ev::undefined() : a[0];
            const int maxFrames = static_cast<int>(std::max(0.0, optNumber(opts, "maxFrames", 4000)));
            const bool held = optBool(opts, "held", true);
            const bool exposure = optBool(opts, "exposure", true);
            // Work whose reasons have not changed for this many frames is
            // stalled (not coming in): the wait ends there.
            const int stallFrames = static_cast<int>(std::max(1.0, optNumber(opts, "stallFrames", 600)));
            // { kinds: ['world service', ...] }: wait for those kinds only.
            std::vector<std::string> kinds;
            if (ev::isObject(opts)) {
                // (Rooted: the reads below may allocate.)
                const ev::Persistent k(ev::getProperty(opts, "kinds"));
                if (ev::isObject(k.get())) {
                    const uint32_t n = static_cast<uint32_t>(optNumber(k.get(), "length", 0));
                    for (uint32_t i = 0; i < n; ++i) {
                        const Value e = ev::getProperty(k.get(), std::to_string(i).c_str());
                        if (ev::isString(e)) kinds.push_back(ev::toUtf8(e));
                    }
                }
            }
            const auto pendingNow = [&engine, &kinds] {
                std::vector<std::string> all = engine.scenePendingWork();
                if (kinds.empty()) return all;
                std::vector<std::string> some;
                for (std::string& r : all)
                    if (std::find(kinds.begin(), kinds.end(), r.substr(0, r.find(':'))) != kinds.end())
                        some.push_back(std::move(r));
                return some;
            };
            // (SceneRenderer::pendingWork's reasons for them, whatever `kinds` says.)
            const auto building = [&engine] {
                for (const std::string& r : engine.scenePendingWork()) {
                    if (r.rfind("pipelines:", 0) == 0 && r.find("building") != std::string::npos) return true;
                    if (r.rfind("images:", 0) == 0) return true;
                }
                return false;
            };
            HeldClock clock(engine, held);
            int frames = 0;
            // The frames each kind of work (a reason's text before its ':')
            // was pending: what the wait was for.
            std::map<std::string, int> waited;
            const auto note = [&waited](const std::vector<std::string>& pending) {
                std::map<std::string, bool> kinds;
                for (const std::string& r : pending) kinds[r.substr(0, r.find(':'))] = true;
                for (const auto& [k, _] : kinds) ++waited[k];
            };
            scene::SceneRenderer::settleAll(true);
            // A frame first: the newest render, and what the page streams
            // in its own frames (a tile cache selects in its update), may
            // predate what the script just changed (the camera), and read
            // then they report the old view settled.
            if (held && exposure) engine.advanceSceneExposure(static_cast<float>(kFrameMs / 1000.0));
            stepFrame(engine);
            frames = 1;
            std::vector<std::string> pending = pendingNow();
            int same = 0;
            // What a frame asks for it learns on the GPU (the shadow pages its
            // depths name, the exposure's meter), and is read back frames
            // later: nothing pending counts once it has stayed so that long.
            constexpr int kReadBack = 4;
            int idle = pending.empty() ? 1 : 0;
            for (; idle < kReadBack && frames < maxFrames && same < stallFrames; ++frames) {
                note(pending);
                // (Held: the exposure adapts as it would over the frame.)
                if (held && exposure) engine.advanceSceneExposure(static_cast<float>(kFrameMs / 1000.0));
                stepFrame(engine);
                std::vector<std::string> now = pendingNow();
                // (Pipelines building and images decoding finish in wall
                // time, not frames: while they are under way an unchanged
                // frame is no stall, and the next waits a moment for them,
                // whatever a kinds filter hides.)
                if (now == pending && building())
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                else
                    same = now == pending ? same + 1 : 0;
                pending = std::move(now);
                idle = pending.empty() ? idle + 1 : 0;
            }
            scene::SceneRenderer::settleAll(false);
            nlohmann::json j;
            j["settled"] = pending.empty();
            j["stalled"] = !pending.empty() && same >= stallFrames;
            j["frames"] = frames;
            j["pending"] = pending;
            j["waited"] = waited;
            // (Said, not waited for: a menu over the scene stays.)
            const std::string cover = eye::sceneCover(engine);
            j["coveredBy"] = cover.empty() ? nlohmann::json(nullptr) : nlohmann::json(cover);
            if (!cover.empty())
                LOG_WARN("perf.settle: %s covers the 3D scene, so a picture shows that and not the scene", cover.c_str());
            return fromJson(j);
        });
    // perf.measure({ frames, warm, step, held, budget, stepMs }): a run of frames,
    // step(i) called before each (the camera moved, the sun turned), each
    // frame's scene render and kernels waited on.
    setPerfFn("measure", 1,
        [&engine](Value, std::span<const Value> a) -> Value {
            const Value opts = a.empty() ? ev::undefined() : a[0];
            const int frames = static_cast<int>(std::max(1.0, optNumber(opts, "frames", 120)));
            const int warm = static_cast<int>(std::max(0.0, optNumber(opts, "warm", 0)));
            const bool held = optBool(opts, "held", false);
            const double budget = optNumber(opts, "budget", 1000.0 / 360.0);
            // A frame is one tick of the clock (advanceTime runs one at most
            // 16 ms long): the page's frame and the render it asks for.
            const double stepMs = std::clamp(optNumber(opts, "stepMs", budget), 0.01, 16.0);
            ev::Persistent step(ev::isObject(opts) ? ev::getProperty(opts, "step") : ev::undefined());
            const ev::Persistent conv(ev::isObject(opts) ? ev::getProperty(opts, "converge") : ev::undefined());
            if (!ev::isUndefined(step.get()) && !ev::isFunction(step.get()))
                return ev::throwTypeError("measure: step must be a function");
            HeldClock clock(engine, held);
            // (The first calls turn the stamps on.) `kernels: false` leaves the
            // dispatches untimed for the run: their stamps serialize the GPU's
            // work (VulkanCompute::setTiming), so the refinement's ms are then
            // those of its dispatches overlapped as they run unmeasured.
            framePasses(engine);
            const bool timeKernels = optBool(opts, "kernels", true);
            struct TimingScope {
                render::VulkanCompute* compute = nullptr;
                bool was = false;
                ~TimingScope() {
                    if (compute) compute->setTiming(was);
                }
            } timingScope;
            if (render::VulkanContext* ctx = engine.vulkanContext()) {
                timingScope.compute = &ctx->compute();
                timingScope.was = ctx->compute().timing();
                ctx->compute().setTiming(timeKernels);
                if (timeKernels) timingScope.compute = nullptr;
            }
            int i = 0;
            // One frame: step(i), then the frame, its GPU work waited on.
            // False when step threw (the throw is the measure's).
            ev::Persistent thrown(ev::undefined());
            const auto frame = [&]() -> bool {
                if (ev::isFunction(step.get())) {
                    Value arg = ev::fromDouble(i);
                    ev::CallResult r = ev::call(step.get(), ev::undefined(), std::span<const Value>(&arg, 1));
                    if (r.thrown) {
                        thrown.set(r.value);
                        return false;
                    }
                }
                engine.advanceTime(stepMs);
                pumpBrokitTicks();
                drainMicrotasksAndLocalFetches();
                return true;
            };
            // The frame's refinement (the background work held for the gap
            // after it: VulkanCompute::beginBackground) run to its end before
            // the next frame begins, as a vblank's wait leaves it the time
            // to: its GPU ms.
            render::VulkanCompute* compute = engine.vulkanContext() ? &engine.vulkanContext()->compute() : nullptr;
            const auto refine = [&]() -> double {
                if (!compute) return 0.0;
                compute->finishBackground();
                return compute->takeBackgroundMs();
            };
            for (int w = 0; w < warm; ++w, ++i) {
                if (!frame()) return ev::throwValue(thrown.get());
                engine.gpuFrameMs(true);
                refine();
            }
            frameKernels(engine);
            refine();
            std::vector<double> gpu, kern, total, wall, back, refined;
            int spill = 0;
            std::map<std::string, double> passSum, kernelSum, backSum;
            nlohmann::json spikes = nlohmann::json::array();
            for (int k = 0; k < frames; ++k, ++i) {
                const auto t0 = std::chrono::steady_clock::now();
                if (!frame()) return ev::throwValue(thrown.get());
                const double ms = engine.gpuFrameMs(true);
                wall.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                const double rm = refine();
                refined.push_back(rm);
                const std::map<std::string, double> passes = framePasses(engine);
                std::map<std::string, double> background;
                const std::map<std::string, double> kernels = frameKernels(engine, &background);
                double km = 0, bm = 0;
                for (const auto& [n, v] : kernels) {
                    km += v;
                    kernelSum[n] += v;
                }
                for (const auto& [n, v] : background) {
                    bm += v;
                    backSum[n] += v;
                }
                back.push_back(bm);
                for (const auto& [n, v] : passes) passSum[n] += v;
                gpu.push_back(ms);
                kern.push_back(km);
                total.push_back(ms + km);
                if (ms + km + rm > budget) ++spill;
                if (ms + km > budget) {
                    nlohmann::json s;
                    s["frame"] = k;
                    s["total"] = ms + km;
                    s["gpu"] = ms;
                    s["kernels"] = km;
                    // What it went on: the passes and kernels of a tenth of
                    // the budget or more.
                    for (const auto& [n, v] : passes) if (v >= 0.1 * budget) s["passes"][n] = v;
                    for (const auto& [n, v] : kernels) if (v >= 0.1 * budget) s["kernelsBy"][n] = v;
                    s["background"] = bm;
                    for (const auto& [n, v] : background) if (v >= 0.1 * budget) s["backgroundBy"][n] = v;
                    spikes.push_back(s);
                }
            }
            nlohmann::json j;
            j["frames"] = frames;
            j["budget"] = budget;
            j["gpu"] = spreadOf(gpu);
            j["kernels"] = spreadOf(kern);
            j["total"] = spreadOf(total);
            j["wall"] = spreadOf(wall);
            j["passes"] = nlohmann::json::object();
            for (const auto& [n, v] : passSum) j["passes"][n] = v / frames;
            j["kernelsBy"] = nlohmann::json::object();
            for (const auto& [n, v] : kernelSum) j["kernelsBy"][n] = v / frames;
            j["background"] = spreadOf(back);
            j["backgroundBy"] = nlohmann::json::object();
            for (const auto& [n, v] : backSum) j["backgroundBy"][n] = v / frames;
            j["refine"] = spreadOf(refined);
            j["over"] = spikes.size();
            j["spill"] = spill;
            j["spikes"] = spikes;

            // converge: N (or { maxFrames, kinds }): then frames with no
            // step, paced and measured alike, until nothing is pending
            // (pendingWork, of `kinds` if given) or N frames: how long the
            // view takes to finish refining after the motion, at the frame
            // rate the budget stands for.
            if (!ev::isUndefined(conv.get())) {
                int maxFrames = 600;
                std::vector<std::string> kinds;
                if (ev::isObject(conv.get())) {
                    maxFrames = static_cast<int>(std::max(1.0, optNumber(conv.get(), "maxFrames", 600)));
                    const ev::Persistent k(ev::getProperty(conv.get(), "kinds"));
                    if (ev::isObject(k.get())) {
                        const uint32_t n = static_cast<uint32_t>(optNumber(k.get(), "length", 0));
                        for (uint32_t q = 0; q < n; ++q) {
                            const Value e = ev::getProperty(k.get(), std::to_string(q).c_str());
                            if (ev::isString(e)) kinds.push_back(ev::toUtf8(e));
                        }
                    }
                } else {
                    maxFrames = static_cast<int>(std::max(1.0, ev::isNumber(conv.get()) ? ev::toDouble(conv.get()) : 600.0));
                }
                const auto pendingNow = [&engine, &kinds] {
                    std::vector<std::string> all = engine.scenePendingWork(), some;
                    if (kinds.empty()) return all;
                    for (std::string& r : all)
                        if (std::find(kinds.begin(), kinds.end(), r.substr(0, r.find(':'))) != kinds.end())
                            some.push_back(std::move(r));
                    return some;
                };
                step.set(ev::undefined());
                std::vector<double> cTotal, cRefine;
                int cSpill = 0, cOver = 0, n = 0;
                std::vector<std::string> pending = pendingNow();
                for (; !pending.empty() && n < maxFrames; ++n, ++i) {
                    if (!frame()) return ev::throwValue(thrown.get());
                    const double ms = engine.gpuFrameMs(true);
                    const double rm = refine();
                    double km = 0;
                    for (const auto& [name, v] : frameKernels(engine)) km += v;
                    cTotal.push_back(ms + km);
                    cRefine.push_back(rm);
                    if (ms + km > budget) ++cOver;
                    if (ms + km + rm > budget) ++cSpill;
                    pending = pendingNow();
                }
                nlohmann::json c;
                c["settled"] = pending.empty();
                c["frames"] = n;
                c["pending"] = pending;
                c["total"] = spreadOf(cTotal);
                c["refine"] = spreadOf(cRefine);
                c["over"] = cOver;
                c["spill"] = cSpill;
                j["converge"] = c;
            }
            return fromJson(j);
        });
    // perf.asyncShaders([on]): whether frames skip what is still compiling
    // (a window's policy) or wait for it (headless's); `on` sets it for the
    // process from now on. Returns the policy in force.
    setPerfFn("asyncShaders", 1,
        [](Value, std::span<const Value> a) -> Value {
            if (!a.empty() && !ev::isUndefined(a[0])) scene::SceneRenderer::setAsyncShaders(ev::toBool(a[0]));
            return ev::fromBool(scene::SceneRenderer::asyncShaders());
        });
    // perf.shaderWork(): the process's first-use shader work so far:
    // { pipelines, pipelineMs, stages, stageMs } (pipelines created and the
    // driver's time on them; the scene's brokernel stages compiled).
    setPerfFn("shaderWork", 0,
        [](Value, std::span<const Value>) -> Value {
            const scene::SceneRenderer::ShaderWork w = scene::SceneRenderer::shaderWork();
            nlohmann::json j;
            j["pipelines"] = w.pipelines;
            j["pipelineMs"] = w.pipelineMs;
            j["stages"] = w.stages;
            j["stageMs"] = w.stageMs;
            return fromJson(j);
        });
    // perf.loadShaderSet(dir | { dir, sources }): set B from a shader tree
    // and/or sources by name.
    setPerfFn("loadShaderSet", 1,
        [&engine](Value, std::span<const Value> a) -> Value {
            ShaderSetArg set;
            std::string err;
            if (a.empty() || !shaderSetArg(a[0], set, &err))
                return ev::throwTypeError(("loadShaderSet: " + err).c_str());
            if (!set.dir.empty()) requireHarnessPathAccess(engine, set.dir, false);  // the harness's (host_access.h)
            scene::SceneRenderer::ShaderSetSummary s;
            if (!scene::SceneRenderer::loadShaderSet(set.dir, set.sources, s, &err))
                return ev::throwTypeError(err.c_str());
            return fromJson(summaryJson(s));
        });
    // perf.useShaderSet('a' | 'b'): the set the scene binds.
    setPerfFn("useShaderSet", 1,
        [](Value, std::span<const Value> a) -> Value {
            const std::string which = a.empty() || !ev::isString(a[0]) ? std::string() : ev::toUtf8(a[0]);
            if (which != "a" && which != "b") return ev::throwTypeError("useShaderSet('a' | 'b')");
            if (!scene::SceneRenderer::useShaderSet(which == "b" ? 1 : 0))
                return ev::throwTypeError("useShaderSet('b'): no shader set B is loaded (perf.loadShaderSet)");
            return ev::undefined();
        });
    // perf.compareShaders({ b, frames, warm, held }): A and B on the same
    // view, a frame each in turn (A B B A ...), each frame's GPU ms waited on.
    setPerfFn("compareShaders", 1,
        [&engine](Value, std::span<const Value> a) -> Value {
            const Value opts = a.empty() ? ev::undefined() : a[0];
            const int frames = static_cast<int>(std::max(1.0, optNumber(opts, "frames", 60)));
            const int warm = static_cast<int>(std::max(0.0, optNumber(opts, "warm", 4)));
            const bool held = optBool(opts, "held", true);
            scene::SceneRenderer::ShaderSetSummary set = scene::SceneRenderer::shaderSetSummary();
            // `b` given: loaded (sources always; a tree unless it is the one loaded).
            const Value b = ev::isObject(opts) ? ev::getProperty(opts, "b") : ev::undefined();
            if (!ev::isUndefined(b)) {
                ShaderSetArg arg;
                std::string err;
                if (!shaderSetArg(b, arg, &err)) return ev::throwTypeError(("compareShaders: " + err).c_str());
                const bool same = arg.sources.empty() && (arg.dir + "/" == set.dir || arg.dir == set.dir);
                if (!same) {
                    if (!arg.dir.empty()) requireHarnessPathAccess(engine, arg.dir, false);
                    if (!scene::SceneRenderer::loadShaderSet(arg.dir, arg.sources, set, &err))
                        return ev::throwTypeError(err.c_str());
                }
            }
            if (!set.loaded)
                return ev::throwTypeError("compareShaders: no set B (pass { b: dir } or { b: { sources } })");
            HeldClock clock(engine, held);
            framePasses(engine);   // (the first call turns the stamps on)
            for (int s = 0; s < 2; ++s) {
                scene::SceneRenderer::useShaderSet(s);
                for (int i = 0; i < warm; ++i) stepFrame(engine);
            }
            engine.gpuFrameMs(true);
            // Per set: each frame's ms and passes, in pair order.
            std::vector<double> frameMs[2];
            std::vector<std::map<std::string, double>> passes[2];
            std::map<std::string, bool> names;
            // Each pair's order drawn at random (a fixed seed): work the scene
            // spreads over frames in a cycle (the clouds' cache slices, the
            // plants' plan) falls on both sets alike, where a fixed order
            // (A B B A ...) gives each set the same phases of it every time.
            uint32_t rng = 0x9e3779b9u;
            for (int k = 0; k < frames; ++k) {
                rng = rng * 1664525u + 1013904223u;
                const bool bFirst = (rng >> 31) != 0;
                for (int j = 0; j < 2; ++j) {
                    const int s = bFirst ? 1 - j : j;
                    scene::SceneRenderer::useShaderSet(s);
                    stepFrame(engine);
                    frameMs[s].push_back(engine.gpuFrameMs(true));
                    passes[s].push_back(framePasses(engine));
                    for (const auto& [n, ms] : passes[s].back()) names[n] = true;
                }
            }
            scene::SceneRenderer::useShaderSet(0);
            nlohmann::json j;
            j["frames"] = frames;
            j["set"] = summaryJson(scene::SceneRenderer::shaderSetSummary());
            const char* keys[2] = {"a", "b"};
            std::map<std::string, std::vector<double>> per[2];
            for (int s = 0; s < 2; ++s) {
                for (const auto& [n, _] : names) {
                    std::vector<double>& v = per[s][n];
                    for (const auto& f : passes[s]) {
                        auto it = f.find(n);
                        v.push_back(it == f.end() ? 0.0 : it->second);
                    }
                }
                nlohmann::json o;
                o["frame"] = summaryOf(frameMs[s]);
                for (const auto& [n, v] : per[s]) o["passes"][n] = summaryOf(v);
                j[keys[s]] = o;
            }
            nlohmann::json d;
            d["frame"] = diffOf(frameMs[0], frameMs[1]);
            for (const auto& [n, _] : names) d["passes"][n] = diffOf(per[0][n], per[1][n]);
            j["diff"] = d;
            return fromJson(j);
        });
    // perf.shaderStats(node): static SPIR-V instruction counts + driver executable stats for a custom-shader node.
    setPerfFn("shaderStats", 1,
        [](Value, std::span<const Value> a) -> Value {
            if (a.empty() || !ev::isObject(a[0])) {
                return ev::throwTypeError("shaderStats(node) requires a SceneNode");
            }
            const ev::Persistent node(a[0]);
            const ev::Persistent fn(ev::getProperty(node.get(), "shaderStats"));
            if (!ev::isFunction(fn.get())) {
                return ev::throwTypeError("shaderStats(node): argument is not a SceneNode with shaderStats()");
            }
            ev::CallResult r = ev::call(fn.get(), node.get(), {});
            if (r.thrown) return ev::throwValue(r.value);
            return r.value;
        });
}

} // namespace bro::bronze_host
