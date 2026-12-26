// The profile's two command lines: bro-ctl profile (an agent-control command)
// and bro-headless --profile (profile_capture.h).

#include "bronze_host/host_natives.h"
#include "bronze_host/profile_capture.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "engine/headless_driver.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace bro::bronze_host {
namespace {

// ---- bro-ctl profile ------------------------------------------------------

constexpr double kLongestSeconds = 600;

/// The profile an agent-control command is waiting for. A thread of its own
/// keeps the time, so the engine runs no frame for it, and asks for the end
/// through the control queue, which wakes the engine's thread.
struct Asked {
    engine::ControlCallPtr call;
    uint64_t serial = 0;
    size_t top = 0;
    bool json = false;
    std::string jsonFile, traceFile;
    std::optional<ProfileReport> before;
    std::thread clock;
    std::mutex mutex;
    std::condition_variable wake;
    bool over = false;

    void stopClock() {
        {
            std::lock_guard lock(mutex);
            over = true;
        }
        wake.notify_all();
        if (clock.joinable()) clock.join();
    }
};
std::unique_ptr<Asked> g_asked;
engine::Engine* g_hooked = nullptr;

void replyWithProfile() {
    const std::unique_ptr<Asked> asked = std::move(g_asked);
    asked->stopClock();
    CapturedProfile profile;
    std::string error;
    if (!finishCapture(!asked->traceFile.empty(), profile, &error)) return asked->call->fail("profile: " + error);

    std::string wrote;
    if (!asked->jsonFile.empty()) {
        if (!writeProfileFile(asked->jsonFile, profileJson(profile.report), &error))
            return asked->call->fail("profile: " + error);
        wrote += "wrote " + asked->jsonFile + "\n";
    }
    if (!asked->traceFile.empty()) {
        if (!writeProfileFile(asked->traceFile, profile.trace, &error))
            return asked->call->fail("profile: " + error);
        wrote += "wrote " + asked->traceFile + "\n";
    }
    std::optional<ProfileComparison> change;
    if (asked->before) change = compareProfiles(*asked->before, profile.report);
    if (asked->json) {
        std::string out = profileJson(profile.report);
        if (change) out = "{\"profile\":" + out + ",\"comparison\":" + comparisonJson(*change) + "}";
        return asked->call->ok(std::move(out));
    }
    std::string out = profileText(profile.report, asked->top);
    if (change) out += "\n" + comparisonText(*change);
    if (!wrote.empty()) out += "\n" + wrote;
    asked->call->ok(std::move(out));
}

void cmdProfile(engine::Engine& engine, const engine::ControlCallPtr& c) {
    // The clock's own request.
    if (const std::string serial = c->option("finish"); !serial.empty()) {
        c->ok();
        if (g_asked && std::to_string(g_asked->serial) == serial) replyWithProfile();
        return;
    }
    if (c->flag("stop")) {
        if (!g_asked) return c->fail("profile: none is running");
        c->ok("stopped; its report goes to the command that started it");
        replyWithProfile();
        return;
    }

    double seconds = 5;
    if (const std::string text = c->arg(0); !text.empty()) {
        char* end = nullptr;
        seconds = std::strtod(text.c_str(), &end);
        if (*end != '\0' || !(seconds > 0) || seconds > kLongestSeconds)
            return c->fail("profile: seconds must be a number up to 600, not '" + text + "'");
    }
    auto asked = std::make_unique<Asked>();
    asked->call = c;
    asked->top = static_cast<size_t>(std::clamp(c->number("top", 15), 1.0, 200.0));
    const std::string json = c->option("json");
    asked->json = json == "true";
    if (!asked->json) asked->jsonFile = json;
    asked->traceFile = c->option("trace");
    if (asked->traceFile == "true") return c->fail("profile: --trace=<file>");
    if (const std::string against = c->option("against"); !against.empty()) {
        if (against == "true") return c->fail("profile: --against=<file>");
        std::string error;
        ProfileReport before;
        if (!readProfileFile(against, before, &error)) return c->fail("profile: " + error);
        asked->before = std::move(before);
    }
    ProfileCaptureOptions options;
    options.threads = c->option("threads", "all");
    if (!isProfileThreads(options.threads))
        return c->fail("profile: --threads is main, workers, js or all, not '" + options.threads + "'");
    options.hz = static_cast<uint32_t>(std::clamp(c->number("hz", 1000), 50.0, 4000.0));
    std::string error;
    if (!startCapture(options, &engine, &error)) return c->fail("profile: " + error);

    static uint64_t serial = 0;
    asked->serial = ++serial;
    g_asked = std::move(asked);
    g_asked->clock = std::thread([a = g_asked.get(), &control = engine.control(), seconds, id = serial] {
        {
            std::unique_lock lock(a->mutex);
            if (a->wake.wait_for(lock, std::chrono::duration<double>(seconds), [a] { return a->over; })) return;
        }
        control.post({"profile", "--finish=" + std::to_string(id)}, 0, [](bool, std::string, std::string) {},
                     engine::ControlServer::inProcess());
    });
    if (g_hooked != &engine) {
        g_hooked = &engine;
        engine.addShutdownHook([] {
            g_hooked = nullptr;
            if (!g_asked) return;
            const std::unique_ptr<Asked> left = std::move(g_asked);
            left->stopClock();
            dropCapture();
            left->call->fail("profile: bro ended before the profile did");
        });
    }
}

// ---- bro-headless --profile -----------------------------------------------

struct HeadlessRun {
    std::vector<std::string> outputs;
    std::optional<ProfileReport> before;
};
std::optional<HeadlessRun> g_run;

} // namespace

void registerProfileControlCommand(engine::Engine& engine) {
    engine.control().registerCommand(
        "profile",
        "[seconds=5] [--hz=1000] [--threads=all|js|main|workers] [--top=15] [--json[=FILE]] [--trace=FILE] "
        "[--against=FILE] | --stop  where the time goes: functions, lines, call paths, parts of the frame, the GPU",
        [&engine](const engine::ControlCallPtr& c) { cmdProfile(engine, c); });
}

bool startHeadlessProfile(const engine::HeadlessProfile& asked) {
    HeadlessRun run;
    run.outputs = asked.outputs;
    std::string error;
    if (!isProfileThreads(asked.threads)) {
        std::fprintf(stderr, "Error: --profile-threads is main, workers, js or all, not '%s'\n", asked.threads.c_str());
        return false;
    }
    if (!asked.against.empty()) {
        ProfileReport before;
        if (!readProfileFile(asked.against, before, &error)) {
            std::fprintf(stderr, "Error: --profile-against: %s\n", error.c_str());
            return false;
        }
        run.before = std::move(before);
    }
    // The page's thread, before its realm registers it: the start-up counts.
    registerProfilerMainThread();
    ProfileCaptureOptions options;
    options.hz = asked.hz;
    options.threads = asked.threads;
    options.label = asked.label;
    if (!startCapture(options, nullptr, &error)) {
        std::fprintf(stderr, "Error: --profile: %s\n", error.c_str());
        return false;
    }
    g_run = std::move(run);
    return true;
}

bool finishHeadlessProfile() {
    if (!g_run) return true;
    const HeadlessRun run = std::move(*g_run);
    g_run.reset();
    CapturedProfile profile;
    std::string error;
    const bool trace = std::any_of(run.outputs.begin(), run.outputs.end(), isTraceName);
    if (!finishCapture(trace, profile, &error)) {
        std::fprintf(stderr, "Error: --profile: %s\n", error.c_str());
        return false;
    }
    std::string text = profileText(profile.report);
    if (run.before) text += "\n" + comparisonText(compareProfiles(*run.before, profile.report));
    bool ok = true;
    for (const std::string& path : run.outputs) {
        if (writeProfileAs(profile, path, &error)) {
            text += "wrote " + path + "\n";
        } else {
            text += "Error: --profile: " + error + "\n";
            ok = false;
        }
    }
    std::fputs(text.c_str(), stderr);
    std::fflush(stderr);
    return ok;
}

int compareProfileFiles(const std::string& before, const std::string& after) {
    ProfileReport a, b;
    std::string error;
    if (!readProfileFile(before, a, &error) || !readProfileFile(after, b, &error)) {
        std::fprintf(stderr, "Error: --profile-compare: %s\n", error.c_str());
        return 1;
    }
    std::fputs(comparisonText(compareProfiles(a, b)).c_str(), stdout);
    std::fflush(stdout);
    return 0;
}

} // namespace bro::bronze_host
