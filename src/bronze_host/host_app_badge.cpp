#include "bronze_host/host_app_badge.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_compartment.h"  // onPageRealmThread
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "platform/desktop_badge.h"

#include <cmath>
#include <memory>
#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

// The page thread's, where the window is. Left by the page's own install,
// before there is a worker.
std::shared_ptr<Mailbox>& pageBox() {
    static auto* box = new std::shared_ptr<Mailbox>();
    return *box;
}

bool show(const platform::desktop::Badge& badge) {
    engine::Engine* e = hostEngine();
    return platform::desktop::setBadge(e ? e->window() : nullptr, badge);
}

Value refused(const char* why) {
    return ev::catchThrow([why]() -> Value { return ev::throwTypeError(why); }).value;
}

// Sets it, here or on the page's thread, and answers with the promise.
Value ask(const platform::desktop::Badge& badge) {
    const ev::Persistent promise(ev::createPromise());
    const std::shared_ptr<Mailbox> page = pageBox();
    if (page && page != threadMailbox()) {
        page->post([badge] { show(badge); });
        ev::resolvePromise(promise.get(), ev::undefined());
    } else if (show(badge)) {
        ev::resolvePromise(promise.get(), ev::undefined());
    } else {
        const ev::Persistent error(refused("setAppBadge: the desktop did not take the badge"));
        ev::rejectPromise(promise.get(), error.get());
    }
    return promise.get();
}

Value setAppBadge(Value, std::span<const Value> a) {
    platform::desktop::Badge badge;
    badge.shown = true;
    if (hasArg(a, 0)) {
        const double n = ev::isObject(a[0]) ? std::nan("") : std::trunc(ev::toDouble(a[0]));
        if (!(n >= 0 && n <= 9007199254740991.0)) {
            const ev::Persistent promise(ev::createPromise());
            const ev::Persistent error(refused("setAppBadge: the count is a whole number from 0"));
            ev::rejectPromise(promise.get(), error.get());
            return promise.get();
        }
        if (n == 0) badge.shown = false;
        else badge.count = static_cast<uint64_t>(n);
    }
    return ask(badge);
}

}  // namespace

void installAppBadge(Value navigator) {
    if (!platform::desktop::hasBadges()) return;
    if (onPageRealmThread()) pageBox() = threadMailbox();
    ObjectBuilder nav(navigator);
    nav.def("setAppBadge", 0, setAppBadge);
    nav.def("clearAppBadge", 0, [](Value, std::span<const Value>) -> Value { return ask({}); });
}

}  // namespace bro::bronze_host
