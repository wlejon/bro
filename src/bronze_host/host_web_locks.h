#pragma once

// navigator.locks (js/web_locks.js): the locks of one app, shared by its
// documents and its workers whatever thread they are on (docs/service-worker-api.js).

#include "bronze_host/host_realm_link.h"

namespace bro::bronze_host {

// Enters js/web_locks.js in the current realm, where `navigator` is.
void installWebLocksModule();

// What the realm holds is released and what it waits for is dropped.
void releaseRealmLocks(const RealmLink& link);

}  // namespace bro::bronze_host
