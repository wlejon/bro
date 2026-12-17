// bro.models (docs/models-api.js): where model weights live. The search list is
// util/model_dirs.h's: BRO_MODELS, then the `models.dirs` setting, then the
// per-user models directory. fetch and available run model_fetch.h's jobs
// on their own threads, installing into the per-user directory from the
// `models.sources` setting's datasets; each promise is settled from a 50 ms
// poll on the host timer table (hostSetTimeout).
//
// Main realm only: the setting is the engine's settings store, which only the
// engine's thread reads. A Worker is handed the directory the page found.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/model_fetch.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "engine/app_permissions.h"
#include "engine/engine.h"
#include "engine/settings.h"
#include "util/model_dirs.h"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ev = bronze::embed;

namespace {

std::string settingString(const char* key) {
    if (auto* eng = bro::bronze_host::hostEngine()) {
        if (auto* s = eng->settings()) return s->getString(key);
    }
    return {};
}

std::vector<std::string> currentDirs() {
    return bro::util::modelDirs(settingString("models.dirs"));
}

// ---- fetch jobs ----------------------------------------------------------------
//
// Each fetchStart answers an id; installs of the same name share one job (one
// staging folder), so two fetch() calls for a model do not race each other.
// A job runs until it settles; one every caller cancelled is asked to stop.
// Settled jobs are destroyed (joined, which is then immediate) on the JS
// thread; one still stopping waits in the registry, never joined from a poll.
// The registry is a cold control path: a mutex is fine (AGENTS.md threading).

using bro::bronze_host::ModelFetchJob;

struct SharedJob {
    std::shared_ptr<ModelFetchJob> job;  // shared only with a successor waiting on it
    int live = 0;  // ids that have not cancelled
};

struct Sub {
    std::shared_ptr<SharedJob> shared;
    bool cancelled = false;
};

struct Registry {
    std::mutex mu;
    int nextId = 1;
    std::map<int, Sub> subs;
    std::vector<std::shared_ptr<SharedJob>> stopping;  // cancelled by every id, not yet settled
    // Ids answered for a fetch the app may not make (no `net`): the poll
    // settles each as failed with the refusal, so the promise rejects with it.
    std::map<int, std::string> refused;
    bool hookInstalled = false;
};

Registry& registry() {
    static Registry r;
    return r;
}

// Under the lock: destroy stopping jobs that have settled.
void reapLocked(Registry& r) {
    r.stopping.erase(std::remove_if(r.stopping.begin(), r.stopping.end(),
                                    [](const std::shared_ptr<SharedJob>& s) {
                                        return s->job->snapshot().state != ModelFetchJob::State::Running;
                                    }),
                     r.stopping.end());
}

void dropRequests();  // below: the JavaScript side's promises

void shutdownFetches() {
    dropRequests();
    Registry& r = registry();
    std::vector<std::shared_ptr<SharedJob>> all;
    {
        std::lock_guard<std::mutex> lk(r.mu);
        for (auto& [id, sub] : r.subs) all.push_back(sub.shared);
        for (auto& s : r.stopping) all.push_back(s);
        r.subs.clear();
        r.stopping.clear();
    }
    for (auto& s : all) s->job->cancel();
    all.clear();  // the last reference joins each thread
}

const char* stateName(ModelFetchJob::State s) {
    switch (s) {
        case ModelFetchJob::State::Running: return "running";
        case ModelFetchJob::State::Done: return "done";
        case ModelFetchJob::State::Failed: return "failed";
        case ModelFetchJob::State::Cancelled: return "cancelled";
    }
    return "failed";
}

int32_t fetchStart(const std::string& n, bool listOnly) {
    if (!bro::util::isModelName(n)) return 0;
    Registry& r = registry();
    // Both an install and a listing reach the network, so both need `net`.
    // Asked before the lock: asking may show a dialog.
    std::string refusal = bro::engine::appPermissions().use(
        "net", (listOnly ? "list model " : "download model ") + n);
    std::lock_guard<std::mutex> lk(r.mu);
    if (!refusal.empty()) {
        const int id = r.nextId++;
        r.refused[id] = std::move(refusal);
        return id;
    }
    reapLocked(r);
    if (!r.hookInstalled) {
        if (auto* eng = bro::bronze_host::hostEngine()) {
            eng->addShutdownHook([] { shutdownFetches(); });
            r.hookInstalled = true;
        }
    }
    std::shared_ptr<SharedJob> shared;
    if (!listOnly) {
        for (auto& [id, sub] : r.subs) {
            const auto& j = sub.shared->job;
            if (!j->listOnly() && j->name() == n && sub.shared->live > 0 &&
                j->snapshot().state == ModelFetchJob::State::Running) {
                shared = sub.shared;
                break;
            }
        }
    }
    if (!shared) {
        // A cancelled install of the same folder may still be stopping: the
        // new one waits for it rather than share its staging files.
        std::shared_ptr<ModelFetchJob> after;
        if (!listOnly) {
            auto stoppingInstall = [&](const std::shared_ptr<SharedJob>& s) {
                return !s->job->listOnly() && s->job->name() == n &&
                       s->job->snapshot().state == ModelFetchJob::State::Running;
            };
            for (auto& s : r.stopping) if (stoppingInstall(s)) after = s->job;
            for (auto& [id, sub] : r.subs) if (sub.shared->live == 0 && stoppingInstall(sub.shared)) after = sub.shared->job;
        }
        shared = std::make_shared<SharedJob>();
        shared->job = std::make_shared<ModelFetchJob>(
            n, bro::util::userModelsDir(),
            bro::bronze_host::parseModelSources(settingString("models.sources")), listOnly, std::move(after));
    }
    ++shared->live;
    const int id = r.nextId++;
    r.subs[id] = Sub{shared, false};
    return id;
}

// One poll of a fetch id: what its job has done, or why it ended.
struct Poll {
    std::string state;  // running, done, failed, cancelled
    int64_t done = 0;
    int64_t total = 0;
    int files = 0;
    std::string file, source, dir, error, code;
};

// A settled (or cancelled) id is forgotten by the poll that reports it.
Poll fetchPoll(int32_t id) {
    Registry& r = registry();
    Poll p;
    std::shared_ptr<SharedJob> drop;  // destroyed after the lock is released
    {
        std::lock_guard<std::mutex> lk(r.mu);
        reapLocked(r);
        if (auto ref = r.refused.find(id); ref != r.refused.end()) {
            p.state = "failed";
            p.code = "permission";
            p.error = ref->second;
            r.refused.erase(ref);
            return p;
        }
        auto it = r.subs.find(id);
        if (it == r.subs.end()) {
            p.state = "failed";
            p.code = "io";
            p.error = "no such fetch";
            return p;
        }
        const ModelFetchJob::Snapshot s = it->second.shared->job->snapshot();
        const bool cancelled = it->second.cancelled;
        p.state = cancelled ? "cancelled" : stateName(s.state);
        p.done = static_cast<int64_t>(s.done);
        p.total = static_cast<int64_t>(s.total);
        p.files = s.files;
        p.file = s.file;
        p.source = s.source;
        p.dir = s.dir;
        p.error = s.error;
        p.code = s.code;
        if (cancelled || s.state != ModelFetchJob::State::Running) {
            drop = std::move(it->second.shared);
            r.subs.erase(it);
            // A job other ids still follow, or one still stopping, is kept.
            if (drop.use_count() > 1) drop.reset();
            else if (drop->job->snapshot().state == ModelFetchJob::State::Running) {
                r.stopping.push_back(std::move(drop));
            }
        }
    }
    return p;
}

void fetchCancel(int32_t id) {
    Registry& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    auto it = r.subs.find(id);
    if (it == r.subs.end() || it->second.cancelled) return;
    it->second.cancelled = true;
    if (--it->second.shared->live == 0) it->second.shared->job->cancel();
}

// ---- the JavaScript side ---------------------------------------------------------

using Value = bronze::Value;

void setString(ev::Persistent& obj, const char* key, const std::string& v) {
    ev::Persistent s(ev::fromUtf8(v));
    obj.set(ev::setProperty(obj.get(), key, s.get()));
}

// `new <ctorName>(message)` off the global object.
Value makeError(const char* ctorName, const std::string& message) {
    ev::Persistent text(ev::fromUtf8(message));
    auto ctor = ev::globalValue(ctorName);
    if (ctor.found && ev::isFunction(ctor.value)) {
        ev::Persistent c(ctor.value);
        const Value arg = text.get();
        auto r = ev::construct(c.get(), std::span<const Value>(&arg, 1));
        if (!r.thrown) return r.value;
    }
    return text.get();
}

// A model name: a non-empty path relative to a models directory, without "..".
// Empty when `v` is one (and `out` holds it), else the TypeError's message.
std::string readName(const char* what, Value v, std::string& out) {
    const std::string bad = std::string("bro.models.") + what + ": ";
    if (!ev::isString(v)) return bad + "name must be a non-empty string";
    out = ev::toUtf8(v);
    if (out.empty()) return bad + "name must be a non-empty string";
    const bool absolute = out[0] == '/' || out[0] == '\\' ||
                          (out.size() > 1 && out[1] == ':' &&
                           ((out[0] >= 'A' && out[0] <= 'Z') || (out[0] >= 'a' && out[0] <= 'z')));
    bool dotdot = false;
    size_t start = 0;
    while (start <= out.size()) {
        size_t end = out.find_first_of("/\\", start);
        if (end == std::string::npos) end = out.size();
        if (out.compare(start, end - start, "..") == 0 && end - start == 2) dotdot = true;
        start = end + 1;
    }
    if (absolute || dotdot) return bad + "name must be a path relative to a models directory, without \"..\"";
    return {};
}

Value stringArray(const std::vector<std::string>& items) {
    return ev::hostArrayOf(items.size(), [&](size_t i) { return ev::fromUtf8(items[i]); });
}

// One fetch() / available() in flight: its promise, the caller's onProgress
// and signal, and the abort listener added to that signal. Kept by key in a
// table rather than captured by the listener, so a function's finalizer
// never frees a Persistent.
struct Request {
    bool listOnly = false;
    int32_t id = 0;
    ev::Persistent promise, onProgress, signal, listener;
    int64_t lastDone = -1, lastTotal = -1;
};

std::map<int, std::unique_ptr<Request>>& requests() {
    static std::map<int, std::unique_ptr<Request>> m;
    return m;
}

void dropRequests() {
    requests().clear();
}

Request* requestOf(int key) {
    auto it = requests().find(key);
    return it == requests().end() ? nullptr : it->second.get();
}

// The signal's reason, else an AbortError DOMException.
Value abortError(Value signalIn) {
    ev::Persistent signal(signalIn);
    if (ev::isObject(signal.get())) {
        Value reason = ev::getProperty(signal.get(), "reason");
        if (!ev::isUndefined(reason)) return reason;
    }
    auto D = ev::globalValue("DOMException");
    if (D.found && ev::isFunction(D.value)) {
        ev::Persistent c(D.value);
        ev::Persistent msg(ev::fromUtf8("The fetch was aborted"));
        ev::Persistent name(ev::fromUtf8("AbortError"));
        const Value args[2] = {msg.get(), name.get()};
        auto r = ev::construct(c.get(), std::span<const Value>(args, 2));
        if (!r.thrown) return r.value;
    }
    ev::Persistent e(makeError("Error", "The fetch was aborted"));
    setString(e, "name", "AbortError");
    setString(e, "code", "aborted");
    return e.get();
}

Value failure(bool listOnly, const Poll& p) {
    ev::Persistent e(makeError("Error", std::string("bro.models.") + (listOnly ? "available" : "fetch") + ": " +
                                            (p.error.empty() ? "failed" : p.error)));
    setString(e, "code", p.code.empty() ? "network" : p.code);
    return e.get();
}

// Settles request `key` and forgets it, taking its listener off the signal.
void settle(int key, bool ok, Value valueIn) {
    ev::Persistent value(valueIn);
    auto it = requests().find(key);
    if (it == requests().end()) return;
    std::unique_ptr<Request> rq = std::move(it->second);
    requests().erase(it);
    if (ev::isObject(rq->signal.get()) && ev::isFunction(rq->listener.get())) {
        Value rm = ev::getProperty(rq->signal.get(), "removeEventListener");
        if (ev::isFunction(rm)) {
            ev::Persistent rmP(rm);
            ev::Persistent type(ev::fromUtf8("abort"));
            const Value args[2] = {type.get(), rq->listener.get()};
            ev::call(rmP.get(), rq->signal.get(), std::span<const Value>(args, 2));
        }
    }
    if (ok) ev::resolvePromise(rq->promise.get(), value.get());
    else ev::rejectPromise(rq->promise.get(), value.get());
}

void onAbort(int key) {
    Request* rq = requestOf(key);
    if (!rq) return;
    fetchCancel(rq->id);
    fetchPoll(rq->id);  // forgets this caller's id
    ev::Persistent err(abortError(rq->signal.get()));
    settle(key, false, err.get());
}

// Polls request `key`'s job, reports progress, and settles it once the job has.
void tick(int key) {
    Request* rq = requestOf(key);
    if (!rq) return;
    const Poll p = fetchPoll(rq->id);
    if (ev::isFunction(rq->onProgress.get()) && (p.done != rq->lastDone || p.total != rq->lastTotal) &&
        (p.total > 0 || p.state != "running")) {
        rq->lastDone = p.done;
        rq->lastTotal = p.total;
        ev::ObjectBuilder info;
        info.set("done", ev::fromDouble(static_cast<double>(p.done)));
        info.set("total", ev::fromDouble(static_cast<double>(p.total)));
        info.set("file", ev::fromUtf8(p.file));
        info.set("files", ev::fromDouble(p.files));
        info.set("source", ev::fromUtf8(p.source));
        ev::Persistent infoP(info.get());
        ev::Persistent fn(rq->onProgress.get());
        const Value arg = infoP.get();
        const ev::CallResult r = ev::call(fn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
        rq = requestOf(key);  // the callback may have aborted it
        if (!rq) return;
        if (r.thrown) {
            ev::Persistent thrown(r.value);
            if (p.state == "running") {
                fetchCancel(rq->id);
                fetchPoll(rq->id);
            }
            settle(key, false, thrown.get());
            return;
        }
    }
    if (p.state == "running") {
        bro::bronze_host::hostSetTimeout([key] { tick(key); }, 50);
        return;
    }
    if (p.state == "cancelled") {
        ev::Persistent err(abortError(rq->signal.get()));
        settle(key, false, err.get());
        return;
    }
    if (!rq->listOnly) {
        if (p.state == "done") settle(key, true, ev::fromUtf8(p.dir));
        else settle(key, false, failure(false, p));
        return;
    }
    if (p.state == "done") {
        ev::ObjectBuilder res;
        res.set("source", ev::fromUtf8(p.source));
        res.set("bytes", ev::fromDouble(static_cast<double>(p.total)));
        res.set("files", ev::fromDouble(p.files));
        settle(key, true, res.get());
    } else if (p.code == "not-found") {
        settle(key, true, ev::null());
    } else {
        settle(key, false, failure(true, p));
    }
}

// fetch(name, opts) / available(name, opts): a promise the job settles.
Value startRequest(bool listOnly, std::span<const Value> args) {
    ev::Persistent promise(ev::createPromise());
    ev::Persistent opts(args.size() > 1 ? args[1] : ev::undefined());
    std::string name;
    const std::string problem = readName(listOnly ? "available" : "fetch",
                                         args.empty() ? ev::undefined() : args[0], name);
    if (!problem.empty()) {
        ev::Persistent err(makeError("TypeError", problem));
        ev::rejectPromise(promise.get(), err.get());
        return promise.get();
    }
    if (!listOnly) {
        const std::string have = bro::util::findModel(name, currentDirs());
        if (!have.empty()) {
            ev::Persistent dir(ev::fromUtf8(have));
            ev::resolvePromise(promise.get(), dir.get());
            return promise.get();
        }
    }

    static int s_nextKey = 1;
    const int key = s_nextKey++;
    auto rq = std::make_unique<Request>();
    rq->listOnly = listOnly;
    rq->promise.set(promise.get());
    if (ev::isObject(opts.get())) {
        Value onProgress = ev::getProperty(opts.get(), "onProgress");
        if (ev::isFunction(onProgress)) rq->onProgress.set(onProgress);
        Value signal = ev::getProperty(opts.get(), "signal");
        if (ev::isObject(signal)) rq->signal.set(signal);
    }
    if (ev::isObject(rq->signal.get()) && ev::toBool(ev::getProperty(rq->signal.get(), "aborted"))) {
        ev::Persistent err(abortError(rq->signal.get()));
        ev::rejectPromise(promise.get(), err.get());
        return promise.get();
    }
    rq->id = fetchStart(name, listOnly);
    Request* raw = rq.get();
    requests()[key] = std::move(rq);

    if (ev::isObject(raw->signal.get())) {
        Value add = ev::getProperty(raw->signal.get(), "addEventListener");
        if (ev::isFunction(add)) {
            ev::Persistent addP(add);
            raw->listener.set(ev::makeFunction(
                [key](Value, std::span<const Value>) -> Value {
                    onAbort(key);
                    return ev::undefined();
                },
                0));
            ev::Persistent type(ev::fromUtf8("abort"));
            const Value addArgs[2] = {type.get(), raw->listener.get()};
            ev::call(addP.get(), raw->signal.get(), std::span<const Value>(addArgs, 2));
        }
    }
    tick(key);
    return promise.get();
}

Value modelsFind(Value, std::span<const Value> args) {
    std::string name;
    const std::string problem = readName("find", args.empty() ? ev::undefined() : args[0], name);
    if (!problem.empty()) return ev::throwTypeError(problem);
    const std::string dir = bro::util::findModel(name, currentDirs());
    return dir.empty() ? ev::null() : ev::fromUtf8(dir);
}

Value modelsDirs(Value, std::span<const Value>) {
    return stringArray(currentDirs());
}

Value modelsSources(Value, std::span<const Value>) {
    std::vector<std::string> labels;
    for (const auto& s : bro::bronze_host::parseModelSources(settingString("models.sources"))) labels.push_back(s.label);
    return stringArray(labels);
}

}  // namespace

namespace bro::bronze_host {

void installModelsApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value modelsObj = ev::getProperty(root.get(), "models");
    if (!ev::isObject(modelsObj)) return;
    ev::bindNamespace(modelsObj, "bro.models")
        .rawProp("dirs", &modelsDirs)  // a fresh array each read: BRO_MODELS and the setting as they are now
        .rawProp("sources", &modelsSources)
        .rawFn("find", 1, &modelsFind)
        .rawFn("fetch", 2, [](Value, std::span<const Value> a) { return startRequest(false, a); })
        .rawFn("available", 2, [](Value, std::span<const Value> a) { return startRequest(true, a); });
}

}  // namespace bro::bronze_host
