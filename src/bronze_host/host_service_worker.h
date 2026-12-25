#pragma once

// Service workers (docs/service-worker-api.js): what the rest of the host
// calls. The registrations, their versions and lifecycle, the clients and the
// events in flight are the broker's (host_service_worker_broker.h); each
// running version is a worker thread (host_worker_role.h) with
// js/service_worker_scope.js for its global, and a page's side is
// js/service_worker.js, entered when the page first names
// navigator.serviceWorker or when a service worker controls it.
//
// They are the app's: an appview is refused at register(). An app that has
// never registered one pays two looks for a file as its page loads, and one
// atomic read a load.

#include "bronze_host/host_realm_link.h"

#include <string>

namespace bro::engine { class Engine; }

namespace bro::bronze_host {

// Whether the app has kept registrations: its page is then read once the realm
// is up, not ahead of it, so that a worker can answer for the page itself.
bool hasServiceWorkers(engine::Engine& engine);
// As the app's page is about to be read (launch, reload, navigation): brings
// back what the app registered and makes the page a client, so that its own
// loads go through the worker that controls it.
void prepareServiceWorkerPage(engine::Engine& engine);
// A document's realm is up, before its scripts: it becomes a client when the
// app has a registration, and is given its side of the API if controlled.
void attachServiceWorkerDocument();
// The same for a worker (`type`: worker, sharedworker), whose script is
// `scriptPath`: one that nothing controls as it starts never is a client.
void attachServiceWorkerToWorker(const std::string& scriptPath, const char* type = "worker");
void endServiceWorkerClient(const RealmLink& link);

// Enters js/service_worker.js in the current realm.
void installServiceWorkerModule();

// Once a frame: ends a worker that an event has held for too long.
void serviceWorkerFrame();
// The app is closing: nothing starts from here on.
void closeServiceWorkers();

}  // namespace bro::bronze_host
