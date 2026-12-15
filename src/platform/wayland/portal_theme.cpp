// The desktop's light/dark preference from the XDG desktop portal
// (org.freedesktop.portal.Settings, org.freedesktop.appearance color-scheme),
// which is where SDL's Wayland backend reads it too. Uses brodbus (sd-bus)
// on a dedicated session connection.
//
// The first question is answered on the asking thread (with a short D-Bus
// timeout, so a session without a portal costs ~nothing); after that a
// background thread re-reads it every two seconds and flags a change.
#include "platform/wayland/wayland_backend.h"

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
#include "brodbus/bus.h"
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace bro::platform::wl {

namespace {

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS

// ReadOne (portal v2) answers v(u); the older Read answers v(v(u)).
int readPortalScheme(brodbus::Bus& bus, const char* method) {
    int result = -1;
    bus.call_method(
        "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Settings",
        method,
        [](brodbus::Message& m) {
            m.append_string("org.freedesktop.appearance");
            m.append_string("color-scheme");
        },
        [&](brodbus::Message& reply) {
            int depth = 0;
            char type = 0;
            const char* contents = nullptr;
            while (depth < 4 && reply.peek_type(&type, &contents) > 0 && type == 'v') {
                if (reply.enter_container('v', contents) < 0) break;
                ++depth;
            }
            if (reply.peek_type(&type, nullptr) > 0 && type == 'u') {
                uint32_t v = 0;
                if (reply.read_uint32(&v)) result = static_cast<int>(v);
            }
            while (depth-- > 0) reply.exit_container();
        },
        nullptr,
        /*timeout_usec=*/250'000);
    return result;
}

int queryColorScheme(brodbus::Bus& bus) {
    int v = readPortalScheme(bus, "ReadOne");
    if (v < 0) v = readPortalScheme(bus, "Read");
    return v < 0 ? 0 : v;
}

struct Watcher {
    std::mutex mu;
    std::condition_variable cv;
    std::unique_ptr<brodbus::Bus> bus;
    std::atomic<int> scheme{0};
    std::atomic<bool> changed{false};
    std::thread thread;
    bool stop = false;

    Watcher() {
        bus = brodbus::Bus::open_user();
        if (!bus) return;
        scheme = queryColorScheme(*bus);
        thread = std::thread([this] {
            std::unique_lock<std::mutex> lock(mu);
            while (!cv.wait_for(lock, std::chrono::seconds(2), [this] { return stop; })) {
                lock.unlock();
                const int v = queryColorScheme(*bus);
                lock.lock();
                if (v != scheme.load()) {
                    scheme = v;
                    changed = true;
                }
            }
        });
    }

    ~Watcher() {
        if (thread.joinable()) {
            {
                std::lock_guard<std::mutex> lock(mu);
                stop = true;
            }
            cv.notify_all();
            thread.join();
        }
        bus.reset();
    }
};

Watcher& watcher() {
    static Watcher w;
    return w;
}

#endif  // BRO_HAVE_BRODBUS

}  // namespace

int portalColorScheme() {
#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
    return watcher().scheme.load();
#else
    return 0;
#endif
}

bool portalColorSchemeChanged() {
#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
    return watcher().changed.exchange(false);
#else
    return false;
#endif
}

}  // namespace bro::platform::wl
