#pragma once

// SharedWorker (js/shared_worker.js): one worker thread per script and name,
// shared by the documents of one app (docs/service-worker-api.js). It ends
// when the last document that connected to it does.

#include "bronze_host/host_realm_link.h"

namespace bro::bronze_host {

void installSharedWorkerModule();
// The realm's connections go, and with the last of them the worker.
void releaseSharedWorkers(const RealmLink& link);

}  // namespace bro::bronze_host
