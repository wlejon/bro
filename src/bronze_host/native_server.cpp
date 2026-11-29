// `bro.server` (docs/server-api.js): the tick rate, uptime and stop request
// of the loop the calling realm runs in. On the main thread that is the engine's
// server loop (bro-server; a windowed bro answers the same members for a script
// that reads them). On a Worker's thread it is the worker's own loop, which
// the worker describes with setWorkerServerControl before its script runs
// (host_worker.cpp) — the launcher hosts a game's server.js in a Worker and
// that script calls bro.server.stop() to end itself.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "engine/engine.h"
#include "util/log.h"

namespace ev = bronze::embed;

namespace {

// Per thread: a Worker sets its own, the main thread never does.
thread_local const bro::bronze_host::WorkerServerControl* t_workerControl = nullptr;

double clampTickRate(double hz) {
    if (!(hz > 0.0)) return 0.0;
    if (hz < 1.0) hz = 1.0;
    if (hz > 1000.0) hz = 1000.0;
    return hz;
}

double serverTickrateGet() {
    if (t_workerControl && t_workerControl->tickRate) return t_workerControl->tickRate();
    auto* eng = bro::bronze_host::hostEngine();
    return eng ? eng->serverTickRate() : 60.0;
}

void serverTickrateSet(double v) {
    const double hz = clampTickRate(v);
    if (t_workerControl && t_workerControl->setTickRate) {
        t_workerControl->setTickRate(hz);
        if (hz > 0.0) {
            LOG_INFO("[server] Tick rate set to %.0f Hz (worker)", hz);
        } else {
            LOG_INFO("[server] Tick mode set to event-driven (worker)");
        }
        return;
    }
    if (auto* eng = bro::bronze_host::hostEngine()) {
        eng->setServerTickRate(hz);
        bro::bronze_host::wakeHostServerWait();
        if (hz > 0.0) {
            LOG_INFO("[server] Tick rate set to %.0f Hz", hz);
        } else {
            LOG_INFO("[server] Tick mode set to event-driven");
        }
    }
}

double serverUptimeGet() {
    if (t_workerControl && t_workerControl->uptimeSec) return t_workerControl->uptimeSec();
    auto* eng = bro::bronze_host::hostEngine();
    return eng ? eng->serverUptime() : 0.0;
}

void serverStop() {
    if (t_workerControl && t_workerControl->stop) {
        t_workerControl->stop();
        LOG_INFO("[server] Stop requested (worker)");
        return;
    }
    if (auto* eng = bro::bronze_host::hostEngine()) {
        eng->requestServerStop();
        bro::bronze_host::wakeHostServerWait();
        LOG_INFO("[server] Stop requested");
    }
}

}  // namespace

namespace bro::bronze_host {

void installServerApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value serverObj = ev::getProperty(root.get(), "server");
    if (!ev::isObject(serverObj)) return;
    ev::bindNamespace(serverObj, "bro.server")
        .prop<&serverTickrateGet, &serverTickrateSet>("tickrate")
        .prop<&serverUptimeGet>("uptime")
        .fn<&serverStop>("stop");
}

void setWorkerServerControl(const WorkerServerControl* control) {
    t_workerControl = control;
}

bool onWorkerThread() {
    return t_workerControl != nullptr;
}

}  // namespace bro::bronze_host
