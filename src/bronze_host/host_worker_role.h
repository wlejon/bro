#pragma once

// A worker thread that is no page's `new Worker`: a SharedWorker's, a service
// worker's. The thread, its realm and its loop are WorkerInstance's
// (host_worker_thread.cpp); what differs is this. Its methods run on the
// worker's thread.

#include "bronze_host/host_realm_link.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace bro::engine { class AppPermissions; }
namespace bro::util { class AssetMounts; }

namespace bro::bronze_host {

class WorkerRole {
public:
    virtual ~WorkerRole() = default;

    // The class its global object is one of (SharedWorkerGlobalScope).
    virtual const char* globalClass() const = 0;
    virtual std::shared_ptr<Mailbox> mailbox() const = 0;
    virtual WebOrigin origin() const = 0;
    // The global's `location`, and its `name` for the kinds that have one.
    virtual std::string url() const = 0;
    virtual std::optional<std::string> name() const { return std::nullopt; }
    // After the realm's globals, before the script.
    virtual void install() = 0;
    // The script has run to its end, or it could not be read, did not compile
    // or threw. What the mailbox holds is run after this.
    virtual void scriptRan(bool ok, const std::string& error) = 0;
    // An error no handler in the worker took, instead of a Worker's `error`.
    virtual void reportError(const std::string& message, const std::string& file, int line) = 0;
    // Once a turn of the loop: true ends the worker.
    virtual bool idle() = 0;
    // Its script called close(): it takes nothing more, and ends.
    virtual void closing() {}
    // The thread is ending and its realm still stands.
    virtual void ended() = 0;

    // importScripts: the text of `url`, or nothing to read it. What was read
    // is handed to imported().
    virtual std::optional<std::string> importedText(const std::string&) { return std::nullopt; }
    virtual void imported(const std::string&, const std::string&) {}
};

struct RoleWorkerScript {
    std::string path;        // absolute
    std::string source;      // its text, empty to read `path`
    std::string baseFolder;  // what its fs and fetch paths are relative to
    std::string appDir;
    const util::AssetMounts* mounts = nullptr;
    bool module = false;
    bool gpu = false;        // WorkerInstance::setGpu
    std::shared_ptr<engine::AppPermissions> grants;  // WorkerInstance::setGrants
};

// Starts the thread. The answer names it for stopRoleWorker. Any thread.
uint64_t startRoleWorker(RoleWorkerScript script, std::unique_ptr<WorkerRole> role);
// Has it end, without waiting; a no-op for one that has. Any thread.
void stopRoleWorker(uint64_t id);
// Joins the threads that have ended, a page's Workers whose objects are gone
// (retireWorker) among them. The page's thread, each frame.
void reapRoleWorkers();
// Has every one end, without waiting.
void requestStopOfRoleWorkers();
// Ends and joins every one.
void stopAllRoleWorkers();

}  // namespace bro::bronze_host
