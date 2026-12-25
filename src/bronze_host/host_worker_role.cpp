#include "bronze_host/host_worker_role.h"

#include "bronze_host/host_worker_internal.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

std::mutex g_mu;
// And those whose Worker object is gone (retireWorker).
std::vector<std::unique_ptr<WorkerInstance>> g_running;
std::atomic<size_t> g_count{0};  // so a frame with none takes no lock
// Numbers apart from those of the page's own workers, which a seeded run counts
// on (host_repeatable.h): a service worker left registered by an earlier run
// starts when it likes.
std::atomic<uint64_t> g_nextId{1ull << 32};

}  // namespace

uint64_t startRoleWorker(RoleWorkerScript script, std::unique_ptr<WorkerRole> role) {
    const uint64_t id = g_nextId.fetch_add(1, std::memory_order_relaxed);
    auto worker = std::make_unique<WorkerInstance>(std::move(script.path), std::move(script.baseFolder), script.mounts,
                                                   id, std::move(script.source), script.module, std::string(),
                                                   std::move(script.appDir));
    worker->setGpu(script.gpu);
    worker->setGrants(std::move(script.grants));
    worker->setRole(std::move(role));
    std::lock_guard<std::mutex> lock(g_mu);
    worker->start();
    g_running.push_back(std::move(worker));
    g_count.store(g_running.size(), std::memory_order_release);
    return id;
}

void stopRoleWorker(uint64_t id) {
    std::lock_guard<std::mutex> lock(g_mu);
    for (const auto& w : g_running)
        if (w->id() == id) w->requestStop();
}

void reapRoleWorkers() {
    if (g_count.load(std::memory_order_acquire) == 0) return;
    std::vector<std::unique_ptr<WorkerInstance>> ended;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (auto it = g_running.begin(); it != g_running.end();) {
            if ((*it)->isAlive()) {
                ++it;
            } else {
                ended.push_back(std::move(*it));
                it = g_running.erase(it);
            }
        }
        g_count.store(g_running.size(), std::memory_order_release);
    }
    // Joined here, outside the lock.
}

void requestStopOfRoleWorkers() {
    std::lock_guard<std::mutex> lock(g_mu);
    for (const auto& w : g_running) w->requestStop();
}

void stopAllRoleWorkers() {
    // Again while there are any: one that ends retires those it made.
    for (;;) {
        std::vector<std::unique_ptr<WorkerInstance>> all;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            all.swap(g_running);
            g_count.store(0, std::memory_order_release);
            for (const auto& w : all) w->requestStop();
        }
        if (all.empty()) return;
    }
}

void retireWorker(std::unique_ptr<WorkerInstance> worker) {
    worker->end();
    worker->dropPageSide();
    if (!worker->isAlive()) return;
    std::lock_guard<std::mutex> lock(g_mu);
    g_running.push_back(std::move(worker));
    g_count.store(g_running.size(), std::memory_order_release);
}

}  // namespace bro::bronze_host
