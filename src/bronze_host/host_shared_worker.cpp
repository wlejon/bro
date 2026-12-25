#include "bronze_host/host_shared_worker.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_worker_internal.h"
#include "bronze_host/host_worker_msg.h"
#include "bronze_host/host_worker_role.h"
#include "engine/engine.h"
#include "util/log.h"
#include "util/object_url.h"
#include <api/api.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

extern "C" void bro_shared_worker_main();
extern "C" void bro_shared_worker_scope_main();

namespace bro::bronze_host {

namespace {

namespace fs = std::filesystem;

struct SharedOwner {
    RealmLink link;
    uint64_t object = 0;  // js/shared_worker.js's name for the SharedWorker
};

struct SharedRun {
    std::string origin, script, name;
    bool module = false;
    uint64_t worker = 0;
    std::shared_ptr<Mailbox> box = std::make_shared<Mailbox>();
    std::vector<SharedOwner> owners;
};

std::mutex g_mu;
std::vector<std::shared_ptr<SharedRun>> g_runs;

std::string textOf(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

fs::path pathOf(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

void tellError(const SharedOwner& owner, const std::string& message) {
    postToRealm(owner.link, [object = owner.object, message] {
        const ev::Persistent text(ev::fromUtf8(message));
        const Value args[2] = {ev::fromDouble(static_cast<double>(object)), text.get()};
        callRealmHook("shared worker", args);
    });
}

// Takes `run` off the table, so that the next SharedWorker of its name makes
// a new one.
bool forget(const std::shared_ptr<SharedRun>& run) {
    std::lock_guard<std::mutex> lock(g_mu);
    return std::erase(g_runs, run) > 0;
}

class SharedWorkerRole final : public WorkerRole {
public:
    SharedWorkerRole(std::shared_ptr<SharedRun> run, WebOrigin origin, std::string url, bool inlineScript)
        : run_(std::move(run)), origin_(std::move(origin)), url_(std::move(url)), inline_(inlineScript) {}

    const char* globalClass() const override { return "SharedWorkerGlobalScope"; }
    std::shared_ptr<Mailbox> mailbox() const override { return run_->box; }
    WebOrigin origin() const override { return origin_; }

    void install() override {
        ev::setGlobalValue("onconnect", ev::null());
        const ev::Persistent global(ev::globalValue("globalThis").value);
        ObjectBuilder n;
        n.set("name", ev::fromUtf8(run_->name));
        n.set("url", ev::fromUtf8(url_));
        n.def("on", 1, [](Value, std::span<const Value> a) -> Value {
            setRealmHook("shared worker scope", argAt(a, 0));
            return ev::undefined();
        });
        ev::setProperty(global.get(), "__bro_shared_worker_scope", n.get());
        ev::runEntry(bro_shared_worker_scope_main);
        ev::deleteProperty(global.get(), "__bro_shared_worker_scope");
        for (const char* name : {"name", "location", "addEventListener", "removeEventListener"})
            adoptGlobalProperty(name);
        if (!inline_) attachServiceWorkerToWorker(run_->script, "sharedworker");
    }

    void scriptRan(bool ok, const std::string& error) override {
        if (ok) return;
        std::vector<SharedOwner> owners;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            owners = run_->owners;
            std::erase(g_runs, run_);
        }
        failed_ = true;
        for (const SharedOwner& o : owners) tellError(o, error);
    }

    void reportError(const std::string& message, const std::string& file, int line) override {
        LOG_ERROR("[bronze:shared worker] %s:%d: %s", file.c_str(), line, message.c_str());
    }

    bool idle() override {
        if (failed_) return true;
        std::lock_guard<std::mutex> lock(g_mu);
        return run_->owners.empty();
    }

    void ended() override { forget(run_); }

private:
    std::shared_ptr<SharedRun> run_;
    WebOrigin origin_;
    std::string url_;
    bool inline_ = false;
    bool failed_ = false;
};

// The port a document sent, on the worker's thread.
void deliverConnect(const Message& msg) {
    std::vector<ev::Persistent> ports;
    const ev::CallResult r = ev::catchThrow([&] { return deserializeMessage(msg, 0, &ports); });
    if (r.thrown || ports.empty()) return;
    const Value args[1] = {ports[0].get()};
    callRealmHook("shared worker scope", args);
}

// (object, script, name, module, port)
Value connectNative(Value, std::span<const Value> a) {
    SharedOwner owner{currentRealmLink(), u64At(a, 0)};
    const std::string url = ev::toUtf8(argAt(a, 1));
    const std::string name = ev::toUtf8(argAt(a, 2));
    const bool module = boolAt(a, 3);
    engine::Engine* eng = hostEngine();
    const Compartment* comp = currentCompartment();
    const WebOrigin origin = currentWebOrigin();
    std::string base = !comp->basePath.empty() ? comp->basePath : origin.appDir;
    if (base.empty()) base = ".";

    // The script, as `new Worker` finds it: a path from the document's
    // folder, a bro://app/ or file: URL, or a blob: or data: URL's text.
    RoleWorkerScript script;
    const bool inlineUrl = util::isObjectURL(url) || url.rfind("data:", 0) == 0;
    std::string location = url;
    if (inlineUrl) {
        std::vector<uint8_t> bytes;
        if (!util::inlineURLBytes(url, bytes))
            return ev::throwTypeError("new SharedWorker('" + url + "'): no such object URL (revoked?)");
        script.source.assign(bytes.begin(), bytes.end());
        script.path = textOf(pathOf(base) / "blob-shared-worker.js");
    } else {
        std::string path, err;
        if (!workerScriptPath(url, path, err))
            return ev::throwTypeError("new SharedWorker('" + url + "'): " + err);
        fs::path full = pathOf(path);
        if (!full.is_absolute()) full = pathOf(base) / full;
        std::error_code ec;
        full = fs::weakly_canonical(fs::absolute(full, ec), ec);
        script.path = textOf(full);
        requirePathAccess(script.path, false);
        const fs::path inside = full.lexically_relative(fs::weakly_canonical(fs::absolute(pathOf(origin.appDir), ec), ec));
        location = inside.empty() || *inside.begin() == ".." ? "file:///" + script.path : "bro://app/" + textOf(inside);
    }
    script.baseFolder = base;
    script.appDir = origin.appDir;
    script.mounts = eng ? &eng->assetMounts() : nullptr;
    script.module = module;

    const Value port = argAt(a, 4);
    auto msg = std::make_shared<Message>();
    const Value transfer[1] = {port};
    if (!serializeMessage(ev::null(), transfer, *msg)) return ev::undefined();

    const std::string key = inlineUrl ? url : script.path;
    std::shared_ptr<SharedRun> run;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (const auto& r : g_runs)
            if (r->origin == origin.key() && r->script == key && r->name == name) run = r;
        if (run && run->module != module) {
            tellError(owner, "a SharedWorker of this script and name runs with another type");
            return ev::undefined();
        }
        if (!run) {
            run = std::make_shared<SharedRun>();
            run->origin = origin.key();
            run->script = key;
            run->name = name;
            run->module = module;
            run->owners.push_back(owner);
            g_runs.push_back(run);
            run->worker = startRoleWorker(std::move(script),
                                          std::make_unique<SharedWorkerRole>(run, origin, location, inlineUrl));
        } else {
            run->owners.push_back(owner);
        }
    }
    run->box->post([msg] { deliverConnect(*msg); });
    return ev::undefined();
}

}  // namespace

void releaseSharedWorkers(const RealmLink& link) {
    std::vector<uint64_t> ending;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (auto it = g_runs.begin(); it != g_runs.end();) {
            SharedRun& run = **it;
            const size_t gone = std::erase_if(run.owners, [&](const SharedOwner& o) { return o.link.sameRealm(link); });
            if (gone && run.owners.empty()) {
                ending.push_back(run.worker);
                it = g_runs.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const uint64_t id : ending) stopRoleWorker(id);
}

void installSharedWorkerModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder n;
    n.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("shared worker", argAt(a, 0));
        return ev::undefined();
    });
    n.def("connect", 5, connectNative);
    ev::setProperty(global.get(), "__bro_shared_worker", n.get());
    ev::runEntry(bro_shared_worker_main);
    ev::deleteProperty(global.get(), "__bro_shared_worker");
    adoptGlobalProperty("SharedWorker");
}

}  // namespace bro::bronze_host
