// captureScreen off the page thread: one app window's picture
// (platform/screen_grab.h grabWindow, PrintWindow on Windows) takes tens of
// milliseconds for a large window, and the desktop's (grab) as long or longer,
// too long for a frame. One capture thread takes the requests in order; a frame
// pump settles their promises on the page thread, in the frame after each
// finishes. The thread is joined by an engine shutdown hook, before the realm
// and its promises go away.

#include "bronze_host/host_window_capture.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_screen_capture.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/capture_path.h"
#include "engine/engine.h"
#include "platform/screen_grab.h"

#include "broimage/encode.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace scr = platform::screen;

struct Job {
    uint64_t seq = 0;
    uint64_t window = 0;
    bool pixels = true;
    // The desktop instead of a window: this rectangle of it.
    bool desktop = false;
    DesktopGrab area;
};

struct Done {
    Job job;
    scr::Status status = scr::Status::Failed;
    scr::Grab grab;
    std::string why;
};

// Control plane (a request a frame at most): a mutex and a condvar.
struct Grabber {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::vector<Done> done;
    bool stopping = false;
    std::thread thread;
    // Page thread only.
    uint64_t nextSeq = 1;
    std::unordered_map<uint64_t, std::unique_ptr<ev::Persistent>> promises;
    bool installed = false;

    void run() {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mu);
                cv.wait(lock, [this] { return stopping || !jobs.empty(); });
                if (stopping) return;
                job = jobs.front();
                jobs.pop_front();
            }
            Done d;
            d.job = job;
            if (job.desktop) {
                const DesktopGrab& a = job.area;
                d.status = scr::grab(a.x, a.y, a.width, a.height, d.grab, d.why, a.cursor);
                if (d.status == scr::Status::Ok && !a.path.empty() &&
                    (!ensureParentDir(a.path) ||
                     !broimage::encode_png_file(a.path, d.grab.rgba.data(), d.grab.width, d.grab.height, 4))) {
                    d.status = scr::Status::Failed;
                    d.why = "writing " + a.path + " failed";
                }
            } else {
                d.status = scr::grabWindow(job.window, d.grab, d.why);
            }
            std::lock_guard<std::mutex> lock(mu);
            done.push_back(std::move(d));
        }
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mu);
            stopping = true;
            jobs.clear();
        }
        cv.notify_all();
        if (thread.joinable()) thread.join();
        done.clear();
        promises.clear();
    }
};

Grabber& grabber() {
    static Grabber* g = new Grabber();  // joined by the shutdown hook, never destroyed at exit
    return *g;
}

const char* codeFor(scr::Status s) {
    switch (s) {
        case scr::Status::Unsupported: return "ENOTSUP";
        case scr::Status::Denied: return "EPERM";
        default: return "EIO";
    }
}

Value captureError(const std::string& message, const char* code) {
    return screenCaptureError("bro.window.captureScreen: " + message, code);
}

void settle(Done& d) {
    Grabber& g = grabber();
    auto it = g.promises.find(d.job.seq);
    if (it == g.promises.end()) return;
    std::unique_ptr<ev::Persistent> promise = std::move(it->second);
    g.promises.erase(it);
    if (d.status != scr::Status::Ok) {
        ev::Persistent err(captureError(d.why, codeFor(d.status)));
        ev::rejectPromise(promise->get(), err.get());
        return;
    }
    ObjectBuilder res;
    res.set("x", ev::fromDouble(d.grab.x));
    res.set("y", ev::fromDouble(d.grab.y));
    res.set("width", ev::fromDouble(d.grab.width));
    res.set("height", ev::fromDouble(d.grab.height));
    if (d.job.desktop) {
        res.set("display", ev::fromDouble(d.job.area.display));
        if (!d.job.area.path.empty()) res.set("path", ev::fromUtf8(d.job.area.path));
    } else {
        res.set("display", ev::fromDouble(-1));
        res.set("window", ev::fromDouble(static_cast<double>(d.job.window)));
    }
    res.set("backend", ev::fromUtf8(d.grab.backend));
    if (d.job.pixels) {
        ev::Persistent px(makeUint8Array(d.grab.rgba));
        res.set("pixels", px.get());
    }
    ev::resolvePromise(promise->get(), res.get());
}

void pump() {
    Grabber& g = grabber();
    std::vector<Done> finished;
    {
        std::lock_guard<std::mutex> lock(g.mu);
        finished.swap(g.done);
    }
    for (Done& d : finished) settle(d);
    if (!finished.empty() && ev::microtasksPending()) ev::drainMicrotasks();
}

}  // namespace

namespace {

Value enqueue(Job job) {
    Grabber& g = grabber();
    ev::Persistent promise(ev::createPromise());
    auto* eng = hostEngine();
    if (!eng) {
        ev::Persistent err(captureError("no engine", "ENOTSUP"));
        ev::rejectPromise(promise.get(), err.get());
        return promise.get();
    }
    if (!g.installed) {
        g.installed = true;
        g.stopping = false;
        g.thread = std::thread([&g] { g.run(); });
        eng->addFramePump([] { pump(); });
        eng->addShutdownHook([] {
            Grabber& gr = grabber();
            gr.stop();
            gr.installed = false;
        });
    }
    job.seq = g.nextSeq++;
    g.promises.emplace(job.seq, std::make_unique<ev::Persistent>(promise.get()));
    {
        std::lock_guard<std::mutex> lock(g.mu);
        g.jobs.push_back(std::move(job));
    }
    g.cv.notify_one();
    return promise.get();
}

}  // namespace

Value captureWindowAsync(uint64_t window, bool pixels) {
    Job job;
    job.window = window;
    job.pixels = pixels;
    return enqueue(std::move(job));
}

Value captureDesktopAsync(const DesktopGrab& area, bool pixels) {
    Job job;
    job.desktop = true;
    job.area = area;
    job.pixels = pixels;
    return enqueue(std::move(job));
}

}  // namespace bro::bronze_host
