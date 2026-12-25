#pragma once

// Whether someone is at the machine, and keeping its screen on for them:
// navigator.wakeLock and IdleDetector (js/presence.js).

#include "bronze_host/host_realm_link.h"

#include <optional>

namespace bro::bronze_host {

// Whether the window system says when the user last did something: where it
// does not, there is no IdleDetector. (Headless has a user the test says.)
bool canTellUserIdle();

struct PretendUser {
    double idleMs = 0;
    bool locked = false;
};
// Headless: what the user is doing, for `__host.setUserIdle`.
void setPretendUser(PretendUser user);
// Whether any page holds a screen wake lock.
bool screenHeldAwake();

// Enter js/presence.js and js/screen_orientation.js in the current realm, a
// page's.
void installPresenceModule();
void installScreenOrientationModule();

// The realm's wake locks go with it.
void releaseRealmWakeLocks(const RealmLink& link);

}  // namespace bro::bronze_host
