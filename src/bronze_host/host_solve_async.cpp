#include "bronze_host/host_solve.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/bronze_host.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace bro::bronze_host {
namespace {

enum class AsyncJobKind : uint8_t {
    Solve,
    SolveWithCert,
    SolveAll,
    LayoutSolve,
    LayoutSolveWithCert,
    Custom,
};

struct CompletedSolverJob {
    AsyncJobKind kind = AsyncJobKind::Solve;
    std::shared_ptr<ev::Persistent> promise;
    SolveJsFormatOpts fmt;
    bronze::check::SolveResult solveRes;
    bronze::check::SolveAllResult solveAllRes;
    bronze::check::LayoutSolution layoutRes;
    AsyncResultBuilder customBuilder;
    std::string prefix;
};

struct ThreadCompletionQueue {
    std::mutex mtx;
    std::vector<CompletedSolverJob> items;
};

thread_local std::shared_ptr<ThreadCompletionQueue> g_tlQueue;

std::shared_ptr<ThreadCompletionQueue> currentThreadQueue() {
    if (!g_tlQueue) {
        g_tlQueue = std::make_shared<ThreadCompletionQueue>();
    }
    return g_tlQueue;
}

std::atomic<uint64_t> g_reloadGen{1};
std::atomic<int> g_inFlight{0};

class SolverThreadPool {
public:
    SolverThreadPool() {
        for (int i = 0; i < 2; ++i) {
            workers_.emplace_back([this] { workerLoop(); });
        }
    }

    ~SolverThreadPool() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }

    void enqueue(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            tasks_.push(std::move(fn));
        }
        cv_.notify_one();
    }

private:
    void workerLoop() {
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [&] { return stopping_ || !tasks_.empty(); });
                if (stopping_ && tasks_.empty()) return;
                task = std::move(tasks_.front());
                tasks_.pop();
            }
            if (task) task();
        }
    }

    std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> tasks_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

SolverThreadPool& solverPool() {
    static SolverThreadPool pool;
    return pool;
}

template <typename Fn>
Value launchAsyncJob(Fn&& work) {
    ev::Persistent promise(ev::createPromise());
    auto pHolder = std::make_shared<ev::Persistent>(promise.get());
    auto q = currentThreadQueue();
    uint64_t gen = g_reloadGen.load(std::memory_order_acquire);
    g_inFlight.fetch_add(1, std::memory_order_relaxed);

    solverPool().enqueue([pHolder, q, gen, work = std::forward<Fn>(work)]() mutable {
        CompletedSolverJob done = work();
        done.promise = pHolder;
        if (g_reloadGen.load(std::memory_order_acquire) == gen) {
            {
                std::lock_guard<std::mutex> lk(q->mtx);
                q->items.push_back(std::move(done));
            }
            wakeHostServerWait();
        }
        g_inFlight.fetch_sub(1, std::memory_order_relaxed);
    });

    return promise.get();
}

Value makeRejectedPromise(const std::string& msg) {
    ev::Persistent promise(ev::createPromise());
    ev::Persistent errVal(ev::fromUtf8(msg));
    ev::rejectPromise(promise.get(), errVal.get());
    return promise.get();
}

Value jsBroSolveAsync(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return makeRejectedPromise("bro.solveAsync(fn, opts): missing function argument");
    }
    std::string fnSrc, err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return makeRejectedPromise("bro.solveAsync: " + err);
    }
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1) && !parseSolveOptions(args[1], opts, fmt, err)) {
        return makeRejectedPromise("bro.solveAsync: " + err);
    }
    return launchAsyncJob([fnSrc = std::move(fnSrc), opts = std::move(opts), fmt]() mutable {
        CompletedSolverJob job;
        job.kind = AsyncJobKind::Solve;
        job.fmt = fmt;
        job.prefix = "bro.solveAsync: ";
        job.solveRes = bronze::check::solveJsFunction(fnSrc, opts);
        return job;
    });
}

Value jsBroSolveWithCertAsync(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return makeRejectedPromise("bro.solveWithCertAsync(fn, opts): missing function argument");
    }
    std::string fnSrc, err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return makeRejectedPromise("bro.solveWithCertAsync: " + err);
    }
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1) && !parseSolveOptions(args[1], opts, fmt, err)) {
        return makeRejectedPromise("bro.solveWithCertAsync: " + err);
    }
    return launchAsyncJob([fnSrc = std::move(fnSrc), opts = std::move(opts), fmt]() mutable {
        CompletedSolverJob job;
        job.kind = AsyncJobKind::SolveWithCert;
        job.fmt = fmt;
        job.prefix = "bro.solveWithCertAsync: ";
        job.solveRes = bronze::check::solveJsFunction(fnSrc, opts);
        return job;
    });
}

Value jsBroSolveAllAsync(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return makeRejectedPromise("bro.solveAllAsync(fn, maxSolutions, opts): missing function argument");
    }
    std::string fnSrc, err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return makeRejectedPromise("bro.solveAllAsync: " + err);
    }
    size_t maxSolutions = 10;
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1)) {
        if (args[1].isNumber()) {
            int32_t m = jsToInt32(args[1].asNumber());
            maxSolutions = (m > 0) ? static_cast<size_t>(m) : 0;
            if (hasArg(args, 2) && !parseSolveOptions(args[2], opts, fmt, err)) {
                return makeRejectedPromise("bro.solveAllAsync: " + err);
            }
        } else if (ev::isObject(args[1])) {
            if (!parseSolveOptions(args[1], opts, fmt, err)) {
                return makeRejectedPromise("bro.solveAllAsync: " + err);
            }
            ev::Persistent optRoot(args[1]);
            Value maxSolV = ev::getProperty(optRoot.get(), "maxSolutions");
            if (maxSolV.isNumber()) {
                int32_t m = jsToInt32(maxSolV.asNumber());
                maxSolutions = (m > 0) ? static_cast<size_t>(m) : 0;
            }
        }
    }
    return launchAsyncJob([fnSrc = std::move(fnSrc), maxSolutions, opts = std::move(opts), fmt]() mutable {
        CompletedSolverJob job;
        job.kind = AsyncJobKind::SolveAll;
        job.fmt = fmt;
        job.prefix = "bro.solveAllAsync: ";
        job.solveAllRes = bronze::check::solveAllJsFunction(fnSrc, maxSolutions, opts);
        return job;
    });
}

Value jsBroLayoutSolveAsync(Value, std::span<const Value> args) {
    ParsedLayoutCall call;
    std::string err;
    if (!parseLayoutCallArgs(args, call, err)) {
        return makeRejectedPromise("bro.layout.solveAsync: " + err);
    }
    return launchAsyncJob([call = std::move(call)]() mutable {
        CompletedSolverJob job;
        job.kind = AsyncJobKind::LayoutSolve;
        job.prefix = "bro.layout.solveAsync: ";
        switch (call.mode) {
            case ParsedLayoutCall::Mode::PredicateOnly:
                job.layoutRes = bronze::check::solveLayoutPredicate({}, call.predicateSrc, call.predOpts);
                break;
            case ParsedLayoutCall::Mode::VarListPredicate:
                job.layoutRes = bronze::check::solveLayoutPredicate(call.varNames, call.predicateSrc, call.predOpts);
                break;
            case ParsedLayoutCall::Mode::Spec:
                job.layoutRes = bronze::check::solveLayoutSpec(call.spec);
                break;
        }
        return job;
    });
}

Value jsBroLayoutSolveWithCertAsync(Value, std::span<const Value> args) {
    ParsedLayoutCall call;
    std::string err;
    if (!parseLayoutCallArgs(args, call, err)) {
        return makeRejectedPromise("bro.layout.solveWithCertAsync: " + err);
    }
    return launchAsyncJob([call = std::move(call)]() mutable {
        CompletedSolverJob job;
        job.kind = AsyncJobKind::LayoutSolveWithCert;
        job.prefix = "bro.layout.solveWithCertAsync: ";
        switch (call.mode) {
            case ParsedLayoutCall::Mode::PredicateOnly:
                job.layoutRes = bronze::check::solveLayoutPredicate({}, call.predicateSrc, call.predOpts);
                break;
            case ParsedLayoutCall::Mode::VarListPredicate:
                job.layoutRes = bronze::check::solveLayoutPredicate(call.varNames, call.predicateSrc, call.predOpts);
                break;
            case ParsedLayoutCall::Mode::Spec:
                job.layoutRes = bronze::check::solveLayoutSpec(call.spec);
                break;
        }
        return job;
    });
}

}  // namespace

void drainSolveAsyncCompletions() {
    if (!g_tlQueue) return;
    std::vector<CompletedSolverJob> ready;
    {
        std::lock_guard<std::mutex> lk(g_tlQueue->mtx);
        if (g_tlQueue->items.empty()) return;
        ready.swap(g_tlQueue->items);
    }
    for (const auto& job : ready) {
        if (!job.promise) continue;
        if (job.kind == AsyncJobKind::Solve || job.kind == AsyncJobKind::SolveWithCert) {
            if (job.solveRes.status == bronze::check::SolveStatus::Error) {
                ev::Persistent errV(ev::fromUtf8(job.prefix + job.solveRes.error));
                ev::rejectPromise(job.promise->get(), errV.get());
            } else {
                ev::Persistent val(job.kind == AsyncJobKind::Solve
                    ? buildSolveResultJs(job.solveRes, job.fmt)
                    : buildSolveWithCertJs(job.solveRes, job.fmt));
                ev::resolvePromise(job.promise->get(), val.get());
            }
        } else if (job.kind == AsyncJobKind::SolveAll) {
            if (job.solveAllRes.stop == bronze::check::SolveStatus::Error) {
                ev::Persistent errV(ev::fromUtf8(job.prefix + job.solveAllRes.error));
                ev::rejectPromise(job.promise->get(), errV.get());
            } else {
                ev::Persistent val(buildSolveAllJs(job.solveAllRes, job.fmt));
                ev::resolvePromise(job.promise->get(), val.get());
            }
        } else if (job.kind == AsyncJobKind::Custom) {
            std::string customErr;
            Value customVal = job.customBuilder ? job.customBuilder(customErr) : ev::undefined();
            if (!customErr.empty()) {
                ev::Persistent errV(ev::fromUtf8(customErr));
                ev::rejectPromise(job.promise->get(), errV.get());
            } else {
                ev::Persistent val(customVal);
                ev::resolvePromise(job.promise->get(), val.get());
            }
        } else {
            if (job.layoutRes.status == bronze::check::SolveStatus::Error) {
                ev::Persistent errV(ev::fromUtf8(job.prefix + job.layoutRes.error));
                ev::rejectPromise(job.promise->get(), errV.get());
            } else {
                ev::Persistent val(job.kind == AsyncJobKind::LayoutSolve
                    ? buildLayoutSolutionJsObject(job.layoutRes)
                    : buildLayoutCertJsObject(job.layoutRes));
                ev::resolvePromise(job.promise->get(), val.get());
            }
        }
    }
}

bool hasSolveAsyncInFlight() {
    if (g_inFlight.load(std::memory_order_relaxed) > 0) return true;
    if (!g_tlQueue) return false;
    std::lock_guard<std::mutex> lk(g_tlQueue->mtx);
    return !g_tlQueue->items.empty();
}

void cancelSolveAsyncForReload() {
    g_reloadGen.fetch_add(1, std::memory_order_acq_rel);
    if (!g_tlQueue) return;
    std::lock_guard<std::mutex> lk(g_tlQueue->mtx);
    g_tlQueue->items.clear();
}

void attachBroSolveAsyncApis(Value broObj) {
    if (!ev::isObject(broObj)) return;
    ObjectBuilder bro(broObj);
    bro.def("solveAsync", 2, jsBroSolveAsync);
    bro.def("solveWithCertAsync", 2, jsBroSolveWithCertAsync);
    bro.def("solveAllAsync", 3, jsBroSolveAllAsync);
}

void attachBroLayoutAsyncApis(Value layoutObj) {
    if (!ev::isObject(layoutObj)) return;
    ObjectBuilder layout(layoutObj);
    layout.def("solveAsync", 3, jsBroLayoutSolveAsync);
    layout.def("solveWithCertAsync", 3, jsBroLayoutSolveWithCertAsync);
}

Value launchCustomSolveAsync(std::function<AsyncResultBuilder()> workFn) {
    return launchAsyncJob([workFn = std::move(workFn)]() mutable {
        CompletedSolverJob job;
        job.kind = AsyncJobKind::Custom;
        if (workFn) job.customBuilder = workFn();
        return job;
    });
}

}  // namespace bro::bronze_host
