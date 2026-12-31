#include "bronze_host/profile_capture.h"

#include "bronze_host/slow_run.h"
#include "embed/embed_profiler.h"
#include "engine/engine.h"
#include "engine/frame_trace.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "util/page_pump.h"
#include "util/frame_phase.h"
#include "util/time.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#endif

namespace bro::bronze_host {
namespace {

namespace ev = bronze::embed;
namespace rt = bronze::runtime;

struct Capture {
    bool running = false;
    std::string label;
    double startMs = 0;
    engine::Engine* engine = nullptr;
    // The frames, each counted at the pump of the one after it.
    double lastFrameStartMs = 0;
    std::vector<double> frameMs;
    // The scene renders, each scene's newest looked at once a frame.
    std::map<const scene::SceneGraph*, double> sceneMs;
    std::vector<double> renderMs;
    bool passesWereTimed = false;
    bool timesKernels = false;  // the compute stamps are this capture's
};

Capture& capture() {
    static Capture c;
    return c;
}
// The engine whose pump calls lookAtFrame.
engine::Engine* g_pumped = nullptr;

void lookAtFrame() {
    Capture& c = capture();
    if (!c.running || !c.engine) return;
    if (const engine::FrameRecord* f = c.engine->frameTrace().last();
        f && f->startMs >= c.startMs && f->startMs != c.lastFrameStartMs) {
        c.lastFrameStartMs = f->startMs;
        c.frameMs.push_back(std::max(f->endMs - f->startMs - f->pacingWaitMs, 0.0));
    }
    for (scene::SceneGraph* g : c.engine->activeSceneGraphs()) {
        const double ms = g->renderer().latestGpuMs();
        const auto [it, fresh] = c.sceneMs.try_emplace(g, ms);
        // A scene's first reading is of a render from before the capture.
        if (!fresh && it->second != ms && ms >= 0) c.renderMs.push_back(ms);
        it->second = ms;
    }
}

void readFrames(Capture& c, ProfileReport& p) {
    if (c.frameMs.empty()) return;
    std::sort(c.frameMs.begin(), c.frameMs.end());
    p.frames.count = c.frameMs.size();
    p.frames.meanMs = std::accumulate(c.frameMs.begin(), c.frameMs.end(), 0.0) / double(c.frameMs.size());
    p.frames.p95Ms = c.frameMs[std::min(c.frameMs.size() - 1, c.frameMs.size() * 95 / 100)];
    p.frames.maxMs = c.frameMs.back();
}

void readGpu(Capture& c, ProfileReport::Gpu& gpu) {
    if (!c.renderMs.empty()) {
        gpu.renders = static_cast<uint32_t>(c.renderMs.size());
        gpu.meanMs = std::accumulate(c.renderMs.begin(), c.renderMs.end(), 0.0) / double(c.renderMs.size());
        gpu.maxMs = *std::max_element(c.renderMs.begin(), c.renderMs.end());
        const auto add = [](std::vector<ProfileReport::GpuPass>& to, const std::vector<std::pair<std::string, double>>& of) {
            for (const auto& [name, ms] : of) {
                if (name == "start") continue;  // when the stream began, not work
                const auto it = std::find_if(to.begin(), to.end(), [&](const auto& p) { return p.name == name; });
                if (it != to.end()) it->ms += ms;
                else to.push_back({name, ms});
            }
        };
        for (scene::SceneGraph* g : c.engine->activeSceneGraphs()) {
            std::vector<std::pair<std::string, double>> passes, compute;
            bool computed = false;
            if (!g->renderer().gpuPasses(passes, compute, computed)) continue;
            add(gpu.passes, passes);
            if (computed) add(gpu.compute, compute);
        }
    }
    if (!c.frameMs.empty()) {
        if (render::VulkanPresenter* presenter = c.engine->vulkanPresenter())
            gpu.presentMs = presenter->presentTiming().totalMs;
    }
    render::VulkanContext* context = c.engine->vulkanContext();
    if (context && c.timesKernels) {
        for (const render::ComputeTime& t : context->compute().takeTimes()) {
            gpu.kernels.push_back({t.background ? t.label + " (background)" : t.label, t.ms, t.dispatches});
        }
        std::sort(gpu.kernels.begin(), gpu.kernels.end(), [](const auto& a, const auto& b) { return a.ms > b.ms; });
    }
}

// Puts the GPU's timing back as it was, and forgets the capture.
void endCapture() {
    Capture& c = capture();
    if (c.engine) {
        scene::SceneRenderer::timeGpuPasses(c.passesWereTimed);
        if (c.timesKernels && c.engine->vulkanContext()) c.engine->vulkanContext()->compute().setTiming(false);
    }
    c = Capture{};
}

// The names the OS has for the threads that registered none.
void nameThreads(std::vector<rt::ProfilerThread>& threads) {
#if defined(_WIN32)
    using GetDescription = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    const HMODULE kernel = ::GetModuleHandleW(L"kernel32.dll");
    const auto describe = kernel ? reinterpret_cast<GetDescription>(
                                       reinterpret_cast<void*>(::GetProcAddress(kernel, "GetThreadDescription")))
                                 : nullptr;
    if (!describe) return;
    for (rt::ProfilerThread& t : threads) {
        if (!t.name.empty()) continue;
        const HANDLE h = ::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, t.id);
        if (!h) continue;
        PWSTR text = nullptr;
        if (SUCCEEDED(describe(h, &text)) && text) {
            const int size = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
            if (size > 1) {
                t.name.resize(static_cast<size_t>(size));
                ::WideCharToMultiByte(CP_UTF8, 0, text, -1, t.name.data(), size, nullptr, nullptr);
                t.name.pop_back();  // its terminator
            }
            ::LocalFree(text);
        }
        ::CloseHandle(h);
    }
#elif defined(__APPLE__)
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS) return;
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        thread_identifier_info_data_t who{};
        mach_msg_type_number_t size = THREAD_IDENTIFIER_INFO_COUNT;
        thread_extended_info_data_t more{};
        mach_msg_type_number_t moreSize = THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(list[i], THREAD_IDENTIFIER_INFO, reinterpret_cast<thread_info_t>(&who), &size) == KERN_SUCCESS &&
            thread_info(list[i], THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&more), &moreSize) == KERN_SUCCESS) {
            for (rt::ProfilerThread& t : threads) {
                if (t.name.empty() && t.id == static_cast<uint32_t>(who.thread_id)) t.name = more.pth_name;
            }
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), count * sizeof(thread_act_t));
#elif defined(__linux__)
    for (rt::ProfilerThread& t : threads) {
        if (!t.name.empty()) continue;
        std::ifstream in("/proc/self/task/" + std::to_string(t.id) + "/comm");
        std::getline(in, t.name);
    }
#endif
}

} // namespace

bool isProfileThreads(const std::string& threads) {
    return threads == "main" || threads == "workers" || threads == "js" || threads == "all";
}

bool startCapture(const ProfileCaptureOptions& options, engine::Engine* engine, std::string* error) {
    if (captureRunning()) {
        if (error) *error = "a profile is already running";
        return false;
    }
    rt::ProfilerOptions o;
    o.hz = options.hz;
    o.tag = &util::g_framePhase;
    if (options.threads == "workers") o.threads = rt::kProfilerThreadWorker;
    else if (options.threads != "main") o.threads = rt::kProfilerThreadMain | rt::kProfilerThreadWorker;
    if (options.threads == "all") {
        o.threads |= rt::kProfilerThreadOther;
        o.processThreads = true;
        o.otherHz = 100;
    }
    pauseSlowRunWatch();
    if (!ev::profilerStart(o, error)) return false;
    Capture& c = capture();
    c = Capture{};
    c.running = true;
    c.label = options.label;
    c.startMs = util::currentTimeMs();
    if (engine) attachProfile(*engine);
    return true;
}

void attachProfile(engine::Engine& engine) {
    Capture& c = capture();
    if (!c.running || c.engine) return;
    c.engine = &engine;
    c.passesWereTimed = scene::SceneRenderer::timeGpuPasses(true);
    if (render::VulkanContext* context = engine.vulkanContext(); context && !context->compute().timing()) {
        context->compute().setTiming(true);
        c.timesKernels = context->compute().timing();
    }
    if (g_pumped == &engine) return;
    g_pumped = &engine;
    engine.addFramePump(lookAtFrame);
    engine.addShutdownHook([] {
        g_pumped = nullptr;
        Capture& at = capture();
        if (!at.running || !at.engine) return;
        // The engine goes first: its GPU objects are not to be asked again.
        scene::SceneRenderer::timeGpuPasses(at.passesWereTimed);
        at.engine = nullptr;
        at.timesKernels = false;
    });
}

bool captureRunning() { return capture().running; }

bool finishCapture(bool wantTrace, CapturedProfile& out, std::string* error) {
    Capture& c = capture();
    if (!c.running) {
        if (error) *error = "no profile is running";
        return false;
    }
    rt::ProfilerStopOptions o;
    o.paths = true;
    rt::ProfilerResult r;
    // Naming the functions reads the symbols of every module, many seconds for
    // a large compiled app: off the page thread, which stays with its window.
    if (!util::runPumping([&] { return ev::profilerStop(o, r, error); })) {
        endCapture();
        return false;
    }
    nameThreads(r.threads);
    out.report = analyzeProfile(r);
    out.report.label = c.label;
    if (c.engine) {
        lookAtFrame();  // the last one
        readGpu(c, out.report.gpu);
    }
    readFrames(c, out.report);
    out.trace = wantTrace ? profileTrace(r) : std::string();
    endCapture();
    return true;
}

void dropCapture() {
    if (!captureRunning()) return;
    rt::ProfilerStopOptions o;
    o.functions = false;
    rt::ProfilerResult r;
    std::string error;
    ev::profilerStop(o, r, &error);
    endCapture();
}

bool isTraceName(const std::string& path) {
    constexpr std::string_view kEnd = ".trace.json";
    return path.size() >= kEnd.size() && path.compare(path.size() - kEnd.size(), kEnd.size(), kEnd) == 0;
}

bool writeProfileAs(const CapturedProfile& profile, const std::string& path, std::string* error) {
    if (isTraceName(path)) return writeProfileFile(path, profile.trace, error);
    const bool text = path.size() >= 4 && path.compare(path.size() - 4, 4, ".txt") == 0;
    return writeProfileFile(path, text ? profileText(profile.report, 40) : profileJson(profile.report), error);
}

} // namespace bro::bronze_host
