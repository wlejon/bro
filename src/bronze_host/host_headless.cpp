#include "bronze_host/host_headless.h"
#include "bronze_host/host_headless_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_notification.h"
#include "bronze_host/host_storage.h"
#include "bronze_host/host_natives.h"  // pollNet
#include "bronze_host/host_builder.h"

#include "engine/control.h"
#include "engine/engine.h"
#include "layout/image_loading.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_media_devices.h"
#include "bronze_host/host_media_session.h"
#include "platform/desktop_notifications.h"
#include "platform/dialogs.h"
#include "util/log.h"
#include <broaudio/api.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>
#include <string>
#include <vector>
#include <span>

namespace bro::bronze_host {

namespace {

// Atomic: a worker thread's uncancelled unhandled rejection fails the run too
// (host_worker.cpp), and it reports from its own thread.
static std::atomic<bool> s_hasTestFailure{false};
static std::atomic<bool> s_testSkipped{false};
static std::vector<std::string> s_scriptArgs;

static Value makeScriptArgsValue() {
    ev::CallResult parsed = ev::parseJson("[]");
    ev::Persistent arr{parsed.value};
    for (uint32_t i = 0; i < s_scriptArgs.size(); ++i) {
        ev::Persistent s{ev::fromUtf8(s_scriptArgs[i])};
        arr.set(ev::setElement(arr.get(), i, s.get()));
    }
    return arr.get();
}

} // namespace

bool hasTestFailure() {
    return s_hasTestFailure;
}

void clearTestFailure() {
    s_hasTestFailure = false;
}

void setTestFailure(bool failed) {
    s_hasTestFailure = failed;
}

bool wasTestSkipped() {
    return s_testSkipped;
}

void setScriptArgs(const std::vector<std::string>& args) {
    s_scriptArgs = args;
    if (isWebHostGlobalsInstalled()) {
        const Rooted val(makeScriptArgsValue());  // registerGlobal allocates
        ev::registerGlobal("scriptArgs", val);
    }
}

void installHeadlessGlobals(engine::Engine& engine) {
    installHeadlessInput(engine);
    installHeadlessFrame(engine);
    installHeadlessTestHooks(engine);

    // The registration defines the global object's property too.
    auto regBoth = [](const char* name, Value valIn) {
        const Rooted val(valIn);
        ev::registerGlobal(name, val);
    };

    // 1. advanceTime(double ms)
    regBoth("advanceTime", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            double ms = a.empty() ? 0.0 : ev::toDouble(a[0]);
            engine.advanceTime(ms);
            broaudio::api::drainMicChunks();
            pumpBrokitTicks();
            pollNet();
            engine.control().pump();
            drainMicrotasksAndLocalFetches();
            return ev::undefined();
        }, 1, "advanceTime"));

    // 1b. advanceRealtime([steps = 1 [, { targetHz, maxDtMs, minWallMs }]])
    regBoth("advanceRealtime", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            int steps = 1;
            if (!a.empty() && !ev::isUndefined(a[0])) {
                const double s = ev::toDouble(a[0]);
                steps = std::isfinite(s) ? std::max(0, satCast<int>(s)) : 0;
            }
            double targetHz = 60.0;
            double maxDtMs = 50.0;
            bool hasMinWall = false;
            double minWallMs = 1000.0 / targetHz;
            if (a.size() > 1 && ev::isObject(a[1])) {
                const Value opts = a[1];
                const Value hzVal = ev::getProperty(opts, "targetHz");
                if (!ev::isUndefined(hzVal)) {
                    const double hz = ev::toDouble(hzVal);
                    if (std::isfinite(hz)) targetHz = hz;
                }
                const Value maxVal = ev::getProperty(opts, "maxDtMs");
                if (!ev::isUndefined(maxVal)) {
                    const double m = ev::toDouble(maxVal);
                    if (std::isfinite(m)) maxDtMs = m;
                }
                const Value minVal = ev::getProperty(opts, "minWallMs");
                if (!ev::isUndefined(minVal)) {
                    hasMinWall = true;
                    const double mw = ev::toDouble(minVal);
                    minWallMs = std::isfinite(mw) ? std::max(0.0, mw) : 0.0;
                }
            }
            maxDtMs = std::clamp(maxDtMs, 1.0, 1000.0);
            if (!hasMinWall) {
                minWallMs = targetHz > 0.0 ? (1000.0 / targetHz) : 0.0;
            }

            using Clock = std::chrono::steady_clock;
            static std::mutex s_realtimeMu;
            static bool s_realtimeInit = false;
            static Clock::time_point s_lastStep;

            const auto callStart = Clock::now();
            std::unique_lock<std::mutex> lock(s_realtimeMu);
            if (!s_realtimeInit) {
                s_lastStep = callStart;
                s_realtimeInit = true;
            }

            double totalSimMs = 0.0;
            for (int i = 0; i < steps; ++i) {
                if (minWallMs > 0.0) {
                    const double elapsedMs =
                        std::chrono::duration<double, std::milli>(Clock::now() - s_lastStep).count();
                    const double remainMs = minWallMs - elapsedMs;
                    if (remainMs > 0.0) {
                        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(remainMs));
                    }
                }
                const auto stepNow = Clock::now();
                double dtMs = std::chrono::duration<double, std::milli>(stepNow - s_lastStep).count();
                if (!std::isfinite(dtMs)) dtMs = 1.0;
                dtMs = std::clamp(dtMs, 1.0, maxDtMs);
                s_lastStep = stepNow;

                lock.unlock();
                engine.advanceTime(dtMs);
                broaudio::api::drainMicChunks();
                pumpBrokitTicks();
                pollNet();
                engine.control().pump();
                drainMicrotasksAndLocalFetches();
                totalSimMs += dtMs;
                lock.lock();
            }
            lock.unlock();

            const double totalWallMs =
                std::chrono::duration<double, std::milli>(Clock::now() - callStart).count();
            ObjectBuilder res;
            res.set("steps", ev::fromDouble(static_cast<double>(steps)));
            res.set("wallMs", ev::fromDouble(totalWallMs));
            res.set("simMs", ev::fromDouble(totalSimMs));
            return res.get();
        }, 2, "advanceRealtime"));

    // 2. flush(): lay out and paint without advancing the clock. Engine::flush
    // does not run the frame callbacks (hostFrame), so the observer pass that
    // the frame seam would have run after layout — ResizeObserver over the
    // boxes flush just measured — is delivered here, as is the net poll; a
    // test that resizes, flushes and expects the observer to have seen it
    // relies on exactly that (tests/layout/test_layout_flush.js).
    regBoth("flush", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            flushHostStorage();
            engine.flush();
            pumpBrokitTicks();
            pollNet();
            fireHostObserverFrame();
            drainMicrotasksAndLocalFetches();
            return ev::undefined();
        }, 0, "flush"));

    // waitForImages([timeoutMs]): frames load images as a window's do (a
    // decode settles at the first frame after it finishes, the gap painted
    // meanwhile); this waits for the decodes in flight and settles them as
    // that frame would (natural size, `complete`, the load / error event
    // queued, decode() and createImageBitmap promises), then lays out. True
    // when none is left decoding.
    regBoth("waitForImages", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            const double timeoutMs = a.empty() || ev::isUndefined(a[0]) ? 10000.0 : ev::toDouble(a[0]);
            pumpHostImageDecodes();  // the lazy ones near the viewport begin
            layout::settleImageLoads(timeoutMs);
            pumpHostImageDecodes();
            engine.flush();
            drainMicrotasksAndLocalFetches();
            return ev::fromBool(layout::imageLoadsPending() == 0);
        }, 1, "waitForImages"));

    // 3. sleep(double ms)
    regBoth("sleep", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            double ms = a.empty() ? 0.0 : ev::toDouble(a[0]);
            engine.advanceTime(ms);
            broaudio::api::drainMicChunks();
            pumpBrokitTicks();
            pollNet();
            engine.control().pump();
            drainMicrotasksAndLocalFetches();
            return ev::undefined();
        }, 1, "sleep"));

    // 4. wallSleep(double ms)
    regBoth("wallSleep", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            double ms = a.empty() ? 0.0 : ev::toDouble(a[0]);
            if (ms > 0.0) {
                std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(ms * 1000.0)));
            }
            // Intentionally do not pollNet() here so scripts can let worker/net threads accumulate work until advanceTime()/flush().
            engine.control().pump();
            drainMicrotasksAndLocalFetches();
            return ev::undefined();
        }, 1, "wallSleep"));

    // 4a. waitUntil(pred [, timeoutMs | { timeoutMs, stepMs, wallMs, step }]):
    // frames until pred() is truthy, which it returns, or false once timeoutMs
    // of wall time (default 30000) has gone by. A frame is step() when given,
    // else advanceTime(stepMs) (default 16), then wallMs of real time (default
    // 4) for the threads a frame waits on. For a test that waits on work
    // rather than counting frames: the count a fast machine needs is not the
    // count a loaded one does.
    regBoth("waitUntil", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty() || !ev::isFunction(a[0]))
                return ev::throwTypeError("waitUntil(pred [, timeoutMs | options]) needs a function");
            const ev::Persistent pred(a[0]);
            double timeoutMs = 30000.0, stepMs = 16.0, wallMs = 4.0;
            ev::Persistent step;
            if (a.size() > 1 && ev::isNumber(a[1])) {
                timeoutMs = ev::toDouble(a[1]);
            } else if (a.size() > 1 && ev::isObject(a[1])) {
                const ev::Persistent opts(a[1]);
                auto num = [&](const char* key, double& out) {
                    const Value v = ev::getProperty(opts.get(), key);
                    if (ev::isNumber(v)) out = ev::toDouble(v);
                };
                num("timeoutMs", timeoutMs);
                num("stepMs", stepMs);
                num("wallMs", wallMs);
                const Value s = ev::getProperty(opts.get(), "step");
                if (ev::isFunction(s)) step.set(s);
            }
            const auto end = std::chrono::steady_clock::now() +
                std::chrono::microseconds(static_cast<int64_t>(std::max(0.0, timeoutMs) * 1000.0));
            for (;;) {
                const ev::CallResult r = ev::call(pred.get(), ev::undefined(), {});
                if (r.thrown) return ev::throwValue(r.value);
                if (ev::toBool(r.value)) return r.value;
                if (std::chrono::steady_clock::now() >= end) return ev::fromBool(false);
                if (ev::isFunction(step.get())) {
                    const ev::CallResult s = ev::call(step.get(), ev::undefined(), {});
                    if (s.thrown) return ev::throwValue(s.value);
                } else {
                    engine.advanceTime(stepMs);
                    broaudio::api::drainMicChunks();
                    pumpBrokitTicks();
                    pollNet();
                }
                if (wallMs > 0.0)
                    std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(wallMs * 1000.0)));
                engine.control().pump();
                drainMicrotasksAndLocalFetches();
            }
        }, 2, "waitUntil"));

    // 4b. runFrames(n [, { stepMs }]): n frames of the windowed frame loop
    // itself — layout and raster threads, presenter to an offscreen target,
    // idle holds — in real time (paced at 60 Hz), or with stepMs > 0 on a
    // clock stepped that much per frame. Returns { frames, presented, held,
    // wallMs }. docs/headless.md, "The windowed pipeline".
    regBoth("runFrames", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            const int n = a.empty() ? 1 : satCast<int>(ev::toDouble(a[0]));
            engine::Engine::PipelineRunOptions opts;
            bool times = false;
            if (a.size() > 1 && ev::isObject(a[1])) {
                const Value s = ev::getProperty(a[1], "stepMs");
                if (!ev::isUndefined(s)) opts.stepMs = ev::toDouble(s);
                const Value hz = ev::getProperty(a[1], "refreshHz");
                if (!ev::isUndefined(hz)) opts.refreshHz = std::max(0.0, ev::toDouble(hz));
                times = ev::toBool(ev::getProperty(a[1], "times"));
                const Value ra = ev::getProperty(a[1], "realAudio");
                if (!ev::isUndefined(ra)) opts.realAudio = ev::toBool(ra);
                const Value al = ev::getProperty(a[1], "audioLatencyMs");
                if (!ev::isUndefined(al)) opts.audioLatencyMs = ev::toDouble(al);
                const Value gl = ev::getProperty(a[1], "gpuLatencyMs");
                if (!ev::isUndefined(gl)) opts.gpuLatencyMs = ev::toDouble(gl);
                const Value rd = ev::getProperty(a[1], "recordDir");
                if (!ev::isUndefined(rd) && !ev::isNull(rd)) opts.recordDir = ev::toUtf8(rd);
                const Value rs = ev::getProperty(a[1], "recordScale");
                if (!ev::isUndefined(rs)) opts.recordScale = ev::toDouble(rs);
            }
            if (opts.realAudio || opts.audioLatencyMs > 0.0) {
                // Open the realtime device here so the Web Audio binding
                // forgets the engine it cached: script audio made after this
                // lands on the new one. (Nodes made before still belong to
                // the old engine; switch realAudio on before making them.)
                engine.configureHeadlessRealtimeAudio(opts.audioLatencyMs, [] { broaudio::api::setAudioEngine(nullptr); });
                broaudio::api::setAudioEngine(engine.audioEngine());
            }
            engine::Engine::PipelineRun run;
            {
                // The frames collect as a window's do (idle and pressure
                // GC), not as frames under a host eval, which never do.
                HostEvalSuspend frames;
                run = engine.runPipelineFrames(n, opts);
            }
            drainMicrotasksAndLocalFetches();
            ev::Persistent o(ev::createObject());
            o.set(ev::setProperty(o.get(), "frames", ev::fromDouble(run.frames)));
            o.set(ev::setProperty(o.get(), "presented", ev::fromDouble(run.presented)));
            o.set(ev::setProperty(o.get(), "held", ev::fromDouble(run.held)));
            o.set(ev::setProperty(o.get(), "wallMs", ev::fromDouble(run.wallMs)));
            // Each frame's wall time, start to start, as the screen sees it.
            std::vector<double> sorted = run.frameMs;
            std::sort(sorted.begin(), sorted.end());
            const auto at = [&](double f) {
                return sorted.empty() ? 0.0 : sorted[static_cast<std::size_t>(f * static_cast<double>(sorted.size() - 1))];
            };
            double sum = 0.0;
            for (double ms : sorted) sum += ms;
            const double period = opts.refreshHz > 0.0 ? 1000.0 / opts.refreshHz : 0.0;
            int missed = 0;  // frames longer than a refresh and a half: a vblank missed
            for (double ms : sorted) missed += period > 0.0 && ms > 1.5 * period ? 1 : 0;
            ev::Persistent f(ev::createObject());
            f.set(ev::setProperty(f.get(), "mean", ev::fromDouble(sorted.empty() ? 0.0 : sum / static_cast<double>(sorted.size()))));
            f.set(ev::setProperty(f.get(), "median", ev::fromDouble(at(0.5))));
            f.set(ev::setProperty(f.get(), "p90", ev::fromDouble(at(0.9))));
            f.set(ev::setProperty(f.get(), "p99", ev::fromDouble(at(0.99))));
            f.set(ev::setProperty(f.get(), "max", ev::fromDouble(sorted.empty() ? 0.0 : sorted.back())));
            f.set(ev::setProperty(f.get(), "missed", ev::fromDouble(missed)));
            o.set(ev::setProperty(o.get(), "frameMs", f.get()));
            if (times) {
                ev::Persistent list(ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(run.frameMs.size())));
                ev::fillTypedArray(list.get(), std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t*>(run.frameMs.data()), run.frameMs.size() * sizeof(double)));
                o.set(ev::setProperty(o.get(), "times", list.get()));
            }
            return o.get();
        }, 2, "runFrames"));

    // 5. assert(bool condition [, const std::string& message])
    regBoth("assert", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            bool cond = !a.empty() && ev::toBool(a[0]);
            std::string msg = a.size() > 1 ? ev::toUtf8(a[1]) : "assertion failed";
            if (!cond) {
                LOG_ERROR("ASSERTION FAILED: %s", msg.c_str());
                setTestFailure(true);
                engine.setTestFailure(true);
                return ev::fromBool(false);
            }
            return ev::fromBool(true);
        }, 2, "assert"));

    // 5b. skipTest(reason): this environment cannot test the script's subject
    // (a model's weights are absent, a feature is compiled out). The run exits
    // 77 — reported SKIP, never PASS — unless something also failed. The
    // script keeps running, so it should do nothing more after the call.
    regBoth("skipTest", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            std::string reason = a.empty() ? "no reason given" : ev::toUtf8(a[0]);
            LOG_INFO("SKIP: %s", reason.c_str());
            s_testSkipped = true;
            return ev::undefined();
        }, 1, "skipTest"));

    // 5c. missingGpuContext(kind): getContext(kind) returned null. A null
    // 'webgl2' / 'scene' context is a bug and FAILS the run, instead of
    // passing it untested.
    regBoth("missingGpuContext", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            std::string kind = a.empty() ? "gpu" : ev::toUtf8(a[0]);
            LOG_ERROR("ASSERTION FAILED: getContext('%s') returned null on a GPU run",
                      kind.c_str());
            setTestFailure(true);
            engine.setTestFailure(true);
            return ev::undefined();
        }, 1, "missingGpuContext"));

    // 6. resize(int w, int h)
    regBoth("resize", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("resize(w, h) requires width and height");
            int w = satCast<int>(ev::toDouble(a[0]));
            int h = satCast<int>(ev::toDouble(a[1]));
            engine.handleResize(w, h);
            engine.flush();
            return ev::undefined();
        }, 2, "resize"));

    // 6b. setDeviceScaleFactor(scale): render as a display with `scale` device
    // px per CSS px — devicePixelRatio, @media (resolution), layer surfaces and
    // screenshots follow; layout and event coordinates stay in CSS px.
    regBoth("setDeviceScaleFactor", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("setDeviceScaleFactor(scale) requires a scale");
            double s = ev::toDouble(a[0]);
            if (!(s > 0.0)) return ev::throwRangeError("setDeviceScaleFactor: scale must be > 0");
            engine.setDeviceScaleFactor(static_cast<float>(s));
            engine.flush();
            return ev::undefined();
        }, 1, "setDeviceScaleFactor"));

    // 6c. openedApps(): what bro.app.open was asked to start (headless starts
    // nothing): [{ id, dir, from, command, args, cwd, spawned }], oldest
    // first. openedApps({ clear: true }) also forgets them.
    regBoth("openedApps", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const bool clear = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "clear"));
            Value v = appOpenRecordsValue();
            if (clear) {
                ev::Persistent keep(v);
                clearAppOpenRecords();
                return keep.get();
            }
            return v;
        }, 1, "openedApps"));

    // 6c2. revealedPaths(): the paths bro.app.revealPath was asked to show
    // (headless opens no file browser), oldest first. revealedPaths({ clear:
    // true }) also forgets them.
    regBoth("revealedPaths", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const bool clear = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "clear"));
            Value v = revealRecordsValue();
            if (clear) {
                ev::Persistent keep(v);
                clearRevealRecords();
                return keep.get();
            }
            return v;
        }, 1, "revealedPaths"));

    // 6d. notifications(): the desktop notifications the page posted
    // (Notification, bro.window.notify), which headless records and does not
    // show: [{ id, title, body, icon, silent, timeout, replacesId, appId,
    // appName, via }].
    // notifications({ clear: true }) also forgets them.
    regBoth("notifications", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const bool clear = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "clear"));
            auto list = platform::desktop::getRecordedNotifications();
            if (clear) platform::desktop::clearRecordedNotifications();
            return hostArrayOf(list.size(), [&list](size_t i) -> Value {
                const auto& n = list[i];
                ObjectBuilder o;
                o.set("id", ev::fromDouble(double(n.id)));
                o.set("title", ev::fromUtf8(n.title));
                o.set("body", ev::fromUtf8(n.body));
                o.set("icon", ev::fromUtf8(n.options.icon));
                o.set("silent", ev::fromBool(n.options.silent));
                o.set("timeout", ev::fromDouble(double(n.options.timeoutMs)));
                o.set("replacesId", ev::fromDouble(double(n.options.replacesId)));
                o.set("appId", ev::fromUtf8(n.options.appId));
                o.set("appName", ev::fromUtf8(n.options.appName));
                o.set("via", ev::fromUtf8(n.via));
                {
                    ev::Persistent actions(hostArrayOf(n.options.actions.size(), [&n](size_t j) -> Value {
                        ObjectBuilder a;
                        a.set("action", ev::fromUtf8(n.options.actions[j].id));
                        a.set("title", ev::fromUtf8(n.options.actions[j].title));
                        return a.get();
                    }));
                    o.set("actions", actions.get());
                }
                o.set("payload", ev::fromUtf8(n.options.payload));
                return o.get();
            });
        }, 1, "notifications"));

    // 6d'. clickNotification(id, action?) / dismissNotification(id): what
    // the desktop reports when the user clicks a posted notification (or
    // its `action` button) or closes it, delivered at the next frame as a
    // real one is (host_notification.cpp). False for an id never posted.
    // notificationActivations({ clear }) lists what reached the page:
    // [{ type, id, action, payload, earlierRun, raised }].
    regBoth("clickNotification", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const uint32_t id = a.empty() ? 0u : static_cast<uint32_t>(ev::toDouble(a[0]));
            const std::string action = a.size() > 1 && !ev::isUndefined(a[1]) ? ev::toUtf8(a[1]) : std::string();
            return ev::fromBool(platform::desktop::simulateNotificationActivation(id, action, false));
        }, 2, "clickNotification"));
    regBoth("dismissNotification", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const uint32_t id = a.empty() ? 0u : static_cast<uint32_t>(ev::toDouble(a[0]));
            return ev::fromBool(platform::desktop::simulateNotificationActivation(id, "", true));
        }, 1, "dismissNotification"));
    // nowPlaying() / mediaCommand(action, seconds?): what the desktop's media
    // controls were last told, and one of their buttons (host_media_session.cpp).
    regBoth("nowPlaying", ev::makeFunction(
        [](Value, std::span<const Value>) -> Value { return nowPlayingValue(); }, 0, "nowPlaying"));
    regBoth("mediaCommand", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const double seconds = a.size() > 1 && ev::isNumber(a[1]) ? ev::toDouble(a[1]) : 0.0;
            if (a.empty() || !sendMediaCommand(ev::toUtf8(a[0]), seconds))
                return ev::throwTypeError("mediaCommand: no such command");
            return ev::undefined();
        }, 2, "mediaCommand"));
    // audioDevices(list) / audioDevicePeak(id): silent devices to plug in and
    // out, and how loud one was played to (host_media_devices.cpp).
    regBoth("audioDevices", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value { return setTestAudioDevices(argAt(a, 0)); }, 1, "audioDevices"));
    regBoth("audioDevicePeak", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            return ev::fromDouble(testAudioDevicePeak(a.empty() ? std::string() : ev::toUtf8(a[0])));
        }, 1, "audioDevicePeak"));
    // audioDeviceClock() / audioDeviceSound(id, from, seconds): what one was
    // given and when, to time the way of a chirp (audioDevices' chirpEvery).
    regBoth("audioDeviceClock", ev::makeFunction(
        [](Value, std::span<const Value>) -> Value { return ev::fromDouble(testAudioDeviceClock()); }, 0, "audioDeviceClock"));
    regBoth("audioDeviceSound", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const auto number = [&](size_t i) { return a.size() > i && ev::isNumber(a[i]) ? ev::toDouble(a[i]) : 0.0; };
            const std::vector<float> sound = testAudioDeviceSound(a.empty() ? std::string() : ev::toUtf8(a[0]), number(1), number(2));
            const Value out = ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(sound.size()));
            if (!sound.empty())
                ev::fillTypedArray(out, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(sound.data()), sound.size() * sizeof(float)));
            return out;
        }, 3, "audioDeviceSound"));
    // notificationResponse(appDir, args, action?, close?): a click (or with
    // close, a dismissal) the desktop delivered to this process for a
    // notification the app at appDir posted, `args` its activation text, as
    // the macOS delegate hands it over (every bro app is one bundle there):
    // 'queued' for this app's own, 'launched' when another app was started
    // for it (openedApps(), from 'notification'), 'dropped'.
    regBoth("notificationResponse", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            auto str = [&](size_t i) { return a.size() > i && ev::isString(a[i]) ? ev::toUtf8(a[i]) : std::string(); };
            const bool close = a.size() > 3 && ev::toBool(a[3]);
            switch (platform::desktop::routeNotificationResponse(str(0), str(1), str(2), close)) {
                case platform::desktop::NotificationRoute::Queued: return ev::fromUtf8("queued");
                case platform::desktop::NotificationRoute::Launched: return ev::fromUtf8("launched");
                case platform::desktop::NotificationRoute::Dropped: break;
            }
            return ev::fromUtf8("dropped");
        }, 4, "notificationResponse"));
    regBoth("notificationActivations", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const bool clear = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "clear"));
            auto list = deliveredNotificationActivations(clear);
            return hostArrayOf(list.size(), [&list](size_t i) -> Value {
                const auto& d = list[i];
                ObjectBuilder o;
                o.set("type", ev::fromUtf8(d.type));
                o.set("id", ev::fromDouble(double(d.id)));
                o.set("action", ev::fromUtf8(d.action));
                o.set("payload", ev::fromUtf8(d.payload));
                o.set("earlierRun", ev::fromBool(d.earlierRun));
                o.set("raised", ev::fromBool(d.raised));
                return o.get();
            });
        }, 1, "notificationActivations"));

    // 6e. lastFileDialogFilter(): the filter the last open/save file dialog
    // was asked for ("Accepted files|wav;mp3;..." for <input accept>), "" for none.
    regBoth("lastFileDialogFilter", ev::makeFunction(
        [](Value, std::span<const Value>) -> Value {
            return ev::fromUtf8(platform::Dialogs::lastFileFilter());
        }, 0, "lastFileDialogFilter"));

    // 6f. requestClose(): what a click on the window's close button asks —
    // fires the cancelable `beforeunload` — and whether the page let it close.
    // Headless never closes on it; a test reads the answer.
    regBoth("requestClose", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            const bool allowed = engine.pageAllowsClose();
            drainMicrotasksAndLocalFetches();
            return ev::fromBool(allowed);
        }, 0, "requestClose"));

    // 7. setDialogAnswer(accept)
    regBoth("setDialogAnswer", ev::makeFunction(
        [](Value, std::span<const Value> a) {
            platform::Dialogs::setAutoDialogAnswer(a.empty() ? true : ev::toBool(a[0]));
            return ev::undefined();
        }, 1, "setDialogAnswer"));

    // 8. setPickedFiles(paths)
    regBoth("setPickedFiles", ev::makeFunction(
        [](Value, std::span<const Value> a) {
            std::vector<std::string> paths;
            if (!a.empty()) {
                const Value& v = a[0];  // the rooted slot, current across the reads
                if (ev::isString(v)) {
                    paths.push_back(ev::toUtf8(v));
                } else if (ev::isObject(v)) {
                    const uint32_t n = std::min<uint32_t>(
                        satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length"))), 65536u);
                    for (uint32_t i = 0; i < n; ++i) {
                        paths.push_back(ev::toUtf8(ev::getElement(v, i)));
                    }
                }
            }
            platform::Dialogs::setPickedFiles(std::move(paths));
            return ev::undefined();
        }, 1, "setPickedFiles"));

    // 9. scriptArgs
    regBoth("scriptArgs", makeScriptArgsValue());
}

} // namespace bro::bronze_host
