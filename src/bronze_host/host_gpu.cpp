// bro.gpu — the runtime GPU-backend probe (docs/gpu-api.js), a plain object
// over brotensor's runtime: which backends this binary registered, which one
// is the default, and per-card memory, name and trim.
//
// Every entry calls `brotensor::init()` first. The CPU backend self-registers
// at static-init time but the CUDA / Metal driver probes run only from
// init(), so a read before it would report CPU on a box with a GPU — the
// silent wrong answer bro.lm and its siblings would then default to. init()
// is idempotent, and the probe is what makes the getters LAZY: an app that
// never touches ML pays for no driver load.
//
// Compiled out with BRO_WITH_TENSOR (the minimal profile links no brotensor
// at all): then `bro.gpu` is not registered, like every other compiled-out
// namespace, rather than answering a canned "cpu".

#include "bronze_host/host_values.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"

#if BRO_WITH_TENSOR

#include <brotensor/runtime.h>
#include <brotensor/tensor.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using DeviceKey = std::pair<int, int>;

DeviceKey keyFor(brotensor::Device d) {
    return {static_cast<int>(d.type), d.index};
}

struct CachedMemInfo {
    bool valid = false;
    bool supported = false;
    std::size_t freeBytes = 0;
    std::size_t totalBytes = 0;
    std::chrono::steady_clock::time_point updatedAt{};
    bool refreshing = false;
};

constexpr auto kMemCacheTtl = std::chrono::milliseconds(500);

class GpuProbeCache {
public:
    static GpuProbeCache& instance() {
        static GpuProbeCache inst;
        return inst;
    }

    ~GpuProbeCache() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    std::string deviceName(brotensor::Device d) {
        const DeviceKey key = keyFor(d);
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = names_.find(key);
            if (it != names_.end()) return it->second;
        }
        std::string queried = brotensor::device_product_name(d);
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto [it, inserted] = names_.emplace(key, std::move(queried));
            return it->second;
        }
    }

    bool memoryInfo(brotensor::Device d, std::size_t& outFree, std::size_t& outTotal) {
        const DeviceKey key = keyFor(d);
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = mem_.find(key);
            if (it != mem_.end() && it->second.valid) {
                outFree = it->second.freeBytes;
                outTotal = it->second.totalBytes;
                const bool supported = it->second.supported;
                if (now - it->second.updatedAt >= kMemCacheTtl && !it->second.refreshing) {
                    it->second.refreshing = true;
                    queueRefreshLocked(d);
                }
                return supported;
            }
        }

        // First probe for this device: seed synchronously once so callers
        // receive an immediate reading, then subsequent calls return from
        // cache in <0.01 ms with background refreshes when stale.
        std::size_t freeB = 0, totalB = 0;
        const bool ok = brotensor::device_mem_info(d, freeB, totalB);
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto& entry = mem_[key];
            entry.valid = true;
            entry.supported = ok;
            entry.freeBytes = freeB;
            entry.totalBytes = totalB;
            entry.updatedAt = std::chrono::steady_clock::now();
        }
        outFree = freeB;
        outTotal = totalB;
        return ok;
    }

    void requestRefresh(brotensor::Device d) {
        std::lock_guard<std::mutex> lock(mu_);
        auto& entry = mem_[keyFor(d)];
        if (entry.valid && !entry.refreshing) {
            entry.refreshing = true;
            queueRefreshLocked(d);
        }
    }

private:
    GpuProbeCache() = default;

    void queueRefreshLocked(brotensor::Device d) {
        if (stop_) return;
        if (!workerStarted_) {
            workerStarted_ = true;
            worker_ = std::thread([this]() { workerLoop(); });
        }
        pending_.push_back(d);
        cv_.notify_one();
    }

    void workerLoop() {
        for (;;) {
            brotensor::Device d = brotensor::Device::cpu();
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this]() { return stop_ || !pending_.empty(); });
                if (stop_) return;
                d = pending_.back();
                pending_.pop_back();
            }
            std::size_t freeB = 0, totalB = 0;
            const bool ok = brotensor::device_mem_info(d, freeB, totalB);
            const auto now = std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> lock(mu_);
                auto& entry = mem_[keyFor(d)];
                entry.valid = true;
                entry.supported = ok;
                if (ok) {
                    entry.freeBytes = freeB;
                    entry.totalBytes = totalB;
                }
                entry.updatedAt = now;
                entry.refreshing = false;
            }
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::map<DeviceKey, std::string> names_;
    std::map<DeviceKey, CachedMemInfo> mem_;
    std::vector<brotensor::Device> pending_;
    std::thread worker_;
    bool workerStarted_ = false;
    bool stop_ = false;
};

const char* backendName(brotensor::Device d) {
    switch (d.type) {
        case brotensor::DeviceType::CUDA:  return "cuda";
        case brotensor::DeviceType::Metal: return "metal";
        case brotensor::DeviceType::VULKAN: return "vulkan";
        case brotensor::DeviceType::CPU:   return "cpu";
    }
    return "cpu";
}

// "cuda", "cuda:1", "vulkan" (or "vk"), "metal", "cpu" — a backend
// name with an optional card index. Anything that is not a string (or names no backend) is the DEFAULT
// device: the probe methods never throw over their argument, so a badge can
// call `memoryInfo(whatever)` and get null rather than a stack.
brotensor::Device deviceArg(std::span<const Value> a, size_t idx) {
    brotensor::Device d = brotensor::default_device();
    if (a.size() <= idx || !ev::isString(a[idx])) return d;
    std::string spec = ev::toUtf8(a[idx]);
    int index = 0;
    const std::size_t colon = spec.find(':');
    if (colon != std::string::npos) {
        index = std::atoi(spec.c_str() + colon + 1);
        if (index < 0) index = 0;
        spec.resize(colon);
    }
    if (spec == "cuda")                       d = brotensor::Device::cuda(index);
    else if (spec == "vulkan" || spec == "vk") d = brotensor::Device::vulkan(index);
    else if (spec == "metal")                 d = brotensor::Device::metal(index);
    else if (spec == "cpu")                   d = brotensor::Device::cpu();
    return d;
}

bool deviceExists(brotensor::Device want) {
    for (auto d : brotensor::available_devices()) {
        if (d == want) return true;
    }
    return false;
}

Value stringArray(const std::vector<const char*>& names) {
    return hostArrayOf(names.size(), [&names](size_t i) { return ev::fromUtf8(names[i]); });
}

}  // namespace

Value makeBroGpuValue() {
    ObjectBuilder gpu;

    // "Is the default device a GPU" — consistent with `backend` by
    // construction, because both read default_device().
    gpu.accessor("available", [](Value, std::span<const Value>) {
        brotensor::init();
        return ev::fromBool(brotensor::default_device().type != brotensor::DeviceType::CPU);
    }, nullptr);

    gpu.accessor("backend", [](Value, std::span<const Value>) {
        brotensor::init();
        return ev::fromUtf8(backendName(brotensor::default_device()));
    }, nullptr);

    // One name per registered BACKEND, not per card: available_devices()
    // lists cuda:0, cuda:1, ... and a badge wants ["cuda", "cpu"].
    gpu.accessor("devices", [](Value, std::span<const Value>) {
        brotensor::init();
        std::vector<const char*> names;
        for (auto d : brotensor::available_devices()) {
            const char* name = backendName(d);
            if (!names.empty() && std::strcmp(names.back(), name) == 0) continue;
            names.push_back(name);
        }
        return stringArray(names);
    }, nullptr);

    // The build's answer, not the driver's: what this binary COULD register.
    gpu.accessor("compiledBackends", [](Value, std::span<const Value>) {
        std::vector<const char*> names{"cpu"};
#if (defined(BROTENSOR_HAS_CUDA) && BROTENSOR_HAS_CUDA) || (!defined(BROTENSOR_HAS_CUDA) && BRO_WITH_TENSOR_CUDA)
        names.push_back("cuda");
#endif
#if (defined(BROTENSOR_HAS_METAL) && BROTENSOR_HAS_METAL) || (!defined(BROTENSOR_HAS_METAL) && BRO_WITH_TENSOR_METAL)
        names.push_back("metal");
#endif
#if (defined(BROTENSOR_HAS_VULKAN) && BROTENSOR_HAS_VULKAN) || (!defined(BROTENSOR_HAS_VULKAN) && BRO_WITH_TENSOR_VULKAN)
        names.push_back("vulkan");
#endif
        return stringArray(names);
    }, nullptr);

    // Cards per backend: 1 for cpu, the card count for a registered GPU
    // backend, 0 for one that is not registered.
    gpu.def("deviceCount", 1, [](Value, std::span<const Value> a) {
        brotensor::init();
        const brotensor::Device want = deviceArg(a, 0);
        int n = 0;
        for (auto d : brotensor::available_devices()) {
            if (d.type == want.type) ++n;
        }
        return ev::fromDouble(n);
    });

    gpu.def("memoryInfo", 1, [](Value, std::span<const Value> a) {
        brotensor::init();
        const brotensor::Device d = deviceArg(a, 0);
        if (!deviceExists(d)) return ev::null();
        std::size_t freeBytes = 0, totalBytes = 0;
        if (!GpuProbeCache::instance().memoryInfo(d, freeBytes, totalBytes)) return ev::null();
        ObjectBuilder o;
        o.set("freeBytes", ev::fromDouble(static_cast<double>(freeBytes)));
        o.set("totalBytes", ev::fromDouble(static_cast<double>(totalBytes)));
        return o.get();
    });

    gpu.def("deviceName", 1, [](Value, std::span<const Value> a) {
        brotensor::init();
        const brotensor::Device d = deviceArg(a, 0);
        if (!deviceExists(d)) return ev::null();
        const std::string name = GpuProbeCache::instance().deviceName(d);
        if (name.empty()) return ev::null();
        return ev::fromUtf8(name);
    });

    gpu.def("trim", 2, [](Value, std::span<const Value> a) {
        brotensor::init();
        const brotensor::Device d = deviceArg(a, 0);
        if (!deviceExists(d)) return ev::fromBool(false);
        std::size_t keepBytes = 0;
        if (a.size() >= 2 && ev::isNumber(a[1])) {
            const double v = ev::toDouble(a[1]);
            if (v > 0) keepBytes = static_cast<std::size_t>(v);
        }
        const bool ok = brotensor::device_mem_trim(d, keepBytes);
        if (ok) GpuProbeCache::instance().requestRefresh(d);
        return ev::fromBool(ok);
    });

    return gpu.get();
}

}  // namespace bro::bronze_host

#else  // !BRO_WITH_TENSOR

#include <string>

namespace bro::bronze_host {

Value makeBroGpuValue() {
    ObjectBuilder gpu;
    gpu.accessor("available", [](Value, std::span<const Value>) {
        return ev::fromBool(false);
    }, nullptr);
    gpu.accessor("backend", [](Value, std::span<const Value>) {
        return ev::fromUtf8("cpu");
    }, nullptr);
    gpu.accessor("devices", [](Value, std::span<const Value>) {
        return hostArrayOf(1, [](size_t) { return ev::fromUtf8("cpu"); });
    }, nullptr);
    gpu.accessor("compiledBackends", [](Value, std::span<const Value>) {
        return hostArrayOf(1, [](size_t) { return ev::fromUtf8("cpu"); });
    }, nullptr);
    // The one registered device is the CPU: 1 for "cpu" and for the default
    // (no / non-string argument), 0 for any named GPU backend — the same
    // answer the real binding gives on a box without one.
    gpu.def("deviceCount", 1, [](Value, std::span<const Value> a) {
        if (a.empty() || !ev::isString(a[0])) return ev::fromDouble(1);
        const std::string spec = ev::toUtf8(a[0]);
        const bool cpu = spec == "cpu" || spec.rfind("cpu:", 0) == 0;
        return ev::fromDouble(cpu ? 1 : 0);
    });
    gpu.def("memoryInfo", 1, [](Value, std::span<const Value>) {
        return ev::null();
    });
    gpu.def("deviceName", 1, [](Value, std::span<const Value>) {
        return ev::null();
    });
    gpu.def("trim", 2, [](Value, std::span<const Value>) {
        return ev::fromBool(false);
    });
    return gpu.get();
}

}  // namespace bro::bronze_host

#endif  // BRO_WITH_TENSOR
