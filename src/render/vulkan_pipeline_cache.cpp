#include "render/vulkan_pipeline_cache.h"
#include "util/log.h"
#include "util/user_dirs.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define BRO_GETPID _getpid
#else
#include <unistd.h>
#define BRO_GETPID getpid
#endif

namespace bro::render {

namespace {

// A cache past this size is removed rather than persisted: the next launch
// starts empty and rebuilds only what it uses, which bounds startup I/O and
// file growth without an LRU.
constexpr size_t kMaxPersistedBytes = 32u << 20;

std::mutex s_registryMutex;
std::vector<std::pair<VkDevice, const VulkanPipelineCache*>> s_registry;

std::string cacheDirectory() {
    if (const char* off = std::getenv("BRO_PIPELINE_CACHE"); off && std::strcmp(off, "0") == 0)
        return {};
    if (const char* dir = std::getenv("BRO_PIPELINE_CACHE_DIR"); dir && *dir) return dir;
    return util::userCacheDir() + "/pipeline-cache";
}

std::string cacheFileName(const VkPhysicalDeviceProperties& props) {
    char head[64];
    std::snprintf(head, sizeof(head), "%04x-%04x-%08x-", props.vendorID, props.deviceID,
                  props.driverVersion);
    std::string name = head;
    for (uint8_t b : props.pipelineCacheUUID) {
        char hex[3];
        std::snprintf(hex, sizeof(hex), "%02x", b);
        name += hex;
    }
    return name + ".bin";
}

// VkPipelineCacheHeaderVersionOne, checked field by field: a blob from another
// device or driver, a truncated file, or garbage is dropped here rather than
// trusted to the driver's own validation.
bool headerMatches(const std::vector<char>& data, const VkPhysicalDeviceProperties& props) {
    if (data.size() < 32) return false;
    uint32_t words[4];
    std::memcpy(words, data.data(), sizeof(words));
    return words[0] >= 32 && words[0] <= data.size() &&
           words[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           words[2] == props.vendorID && words[3] == props.deviceID &&
           std::memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

} // namespace

void VulkanPipelineCache::init(VkDevice device, const VkPhysicalDeviceProperties& props) {
    device_ = device;
    props_ = props;
    const std::string dir = cacheDirectory();
    if (!dir.empty()) path_ = dir + "/" + cacheFileName(props);
    ready_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(s_registryMutex);
        s_registry.emplace_back(device_, this);
    }
    // The read and the driver's parse of it (15 MB, ~20 ms on MoltenVK) on a
    // thread of their own: device creation goes on, and the first pipeline
    // built (the first frame's) waits for what is left. vkCreatePipelineCache
    // needs no external synchronisation on the device.
    pending_ = std::async(std::launch::async, [this] { load(); });
}

namespace {
std::atomic<int> s_driverStartupWaits{0};
} // namespace

DriverStartupWait::DriverStartupWait() { s_driverStartupWaits.fetch_add(1, std::memory_order_relaxed); }
DriverStartupWait::~DriverStartupWait() { s_driverStartupWaits.fetch_sub(1, std::memory_order_relaxed); }
bool DriverStartupWait::active() { return s_driverStartupWaits.load(std::memory_order_relaxed) > 0; }

void VulkanPipelineCache::wait() const {
    if (ready_.load(std::memory_order_acquire)) return;
    DriverStartupWait driver;
    std::lock_guard<std::mutex> lock(waitMutex_);
    if (pending_.valid()) pending_.get();
    ready_.store(true, std::memory_order_release);
}

void VulkanPipelineCache::load() {

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<char> seed;
    if (!path_.empty()) {
        std::ifstream in(path_, std::ios::binary | std::ios::ate);
        if (in) {
            const std::streamoff fileSize = in.tellg();
            if (fileSize > 0 && static_cast<size_t>(fileSize) > kMaxPersistedBytes) {
                LOG_INFO("Vulkan: pipeline cache %s exceeded %zu bytes (%zu); resetting",
                         path_.c_str(), kMaxPersistedBytes, static_cast<size_t>(fileSize));
                in.close();
                std::error_code ec;
                std::filesystem::remove(path_, ec);
            } else if (fileSize >= 32) {
                in.seekg(0, std::ios::beg);
                seed.resize(static_cast<size_t>(fileSize));
                if (!in.read(seed.data(), fileSize)) {
                    seed.clear();
                } else if (!headerMatches(seed, props_)) {
                    LOG_WARN("Vulkan: ignoring pipeline cache %s (not this device/driver's)",
                             path_.c_str());
                    seed.clear();
                }
            }
        }
    }

    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.initialDataSize = seed.size();
    info.pInitialData = seed.empty() ? nullptr : seed.data();
    VkResult res = vkCreatePipelineCache(device_, &info, nullptr, &cache_);
    if (res != VK_SUCCESS && !seed.empty()) {
        LOG_WARN("Vulkan: driver rejected the pipeline cache %s (%d); starting empty",
                 path_.c_str(), res);
        seed.clear();
        info.initialDataSize = 0;
        info.pInitialData = nullptr;
        res = vkCreatePipelineCache(device_, &info, nullptr, &cache_);
    }
    if (res != VK_SUCCESS) {
        LOG_ERROR("Vulkan: vkCreatePipelineCache failed (%d); pipelines build uncached", res);
        cache_ = VK_NULL_HANDLE;
        return;
    }
    loadedSize_ = seed.size();
    const double loadMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LOG_INFO("Vulkan: pipeline cache %s (%zu bytes loaded in %.1f ms)",
             path_.empty() ? "in memory only" : path_.c_str(), loadedSize_, loadMs);
}

void VulkanPipelineCache::shutdown() {
    wait();
    {
        std::lock_guard<std::mutex> lock(s_registryMutex);
        s_registry.erase(std::remove_if(s_registry.begin(), s_registry.end(),
                                        [&](const auto& e) { return e.second == this; }),
                         s_registry.end());
    }
    if (cache_ == VK_NULL_HANDLE) return;

    size_t size = 0;
    if (!path_.empty() && vkGetPipelineCacheData(device_, cache_, &size, nullptr) == VK_SUCCESS) {
        if (size > kMaxPersistedBytes) {
            LOG_INFO("Vulkan: pipeline cache %s exceeded %zu bytes (%zu); removing",
                     path_.c_str(), kMaxPersistedBytes, size);
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        } else if (size > loadedSize_) {
            std::vector<char> data(size);
            // A blob that fails the header check init applies is not written: the
            // next launch would only drop it (lavapipe 26.2 hands back 20 bytes of
            // a 32-byte header).
            if (vkGetPipelineCacheData(device_, cache_, &size, data.data()) == VK_SUCCESS) {
                data.resize(size);
                if (!headerMatches(data, props_))
                    LOG_INFO("Vulkan: the driver's pipeline cache data is malformed; not persisted");
                else if (!writeCacheFile(path_, data.data(), size))
                    LOG_WARN("Vulkan: could not write the pipeline cache to %s", path_.c_str());
            }
        }
    }

    vkDestroyPipelineCache(device_, cache_, nullptr);
    cache_ = VK_NULL_HANDLE;
}

bool writeCacheFile(const std::string& path, const void* data, size_t size) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp." + std::to_string(BRO_GETPID());
    bool written = false;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        written = static_cast<bool>(out);
    }
    if (written) fs::rename(tmp, path, ec);
    if (!written || ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

namespace {
bool s_statsEnabled = false;
bool s_captureEnabled = false;
}  // namespace

bool pipelineStatsEnabled() { return s_statsEnabled; }
void setPipelineStatsEnabled(bool on) { s_statsEnabled = on; }
bool pipelineExecutableCaptureEnabled() { return s_captureEnabled || s_statsEnabled; }
void setPipelineExecutableCaptureEnabled(bool on) { s_captureEnabled = on; }
VkPipelineCreateFlags pipelineStatsFlags() {
    return (s_captureEnabled || s_statsEnabled) ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR : 0;
}

std::vector<PipelineExecutableStats> queryPipelineExecutableStats(VkDevice device, VkPipeline pipeline) {
    std::vector<PipelineExecutableStats> out;
    if (!pipelineExecutableCaptureEnabled() || device == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE) return out;
    auto getProps = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutablePropertiesKHR"));
    auto getStats = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
    if (!getProps || !getStats) return out;
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = pipeline;
    uint32_t count = 0;
    if (getProps(device, &info, &count, nullptr) != VK_SUCCESS || count == 0) return out;
    std::vector<VkPipelineExecutablePropertiesKHR> props(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    if (getProps(device, &info, &count, props.data()) != VK_SUCCESS) return out;
    out.reserve(count);
    for (uint32_t e = 0; e < count; ++e) {
        PipelineExecutableStats exe;
        exe.name = props[e].name;
        exe.description = props[e].description;
        exe.stages = props[e].stages;
        exe.subgroupSize = props[e].subgroupSize;

        VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        ei.pipeline = pipeline;
        ei.executableIndex = e;
        uint32_t n = 0;
        if (getStats(device, &ei, &n, nullptr) == VK_SUCCESS && n > 0) {
            std::vector<VkPipelineExecutableStatisticKHR> stats(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
            if (getStats(device, &ei, &n, stats.data()) == VK_SUCCESS) {
                exe.statistics.reserve(n);
                for (const auto& s : stats) {
                    PipelineStatisticEntry entry;
                    entry.name = s.name;
                    entry.description = s.description;
                    switch (s.format) {
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                        entry.isBool = true;
                        entry.value = s.value.b32 ? 1.0 : 0.0;
                        break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                        entry.value = static_cast<double>(s.value.i64);
                        break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                        entry.value = static_cast<double>(s.value.u64);
                        break;
                    default:
                        entry.value = s.value.f64;
                        break;
                    }
                    exe.statistics.push_back(std::move(entry));
                }
            }
        }
        out.push_back(std::move(exe));
    }
    return out;
}

void logPipelineStats(VkDevice device, VkPipeline pipeline, const std::string& label) {
    if (!s_statsEnabled || pipeline == VK_NULL_HANDLE) return;
    auto getProps = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutablePropertiesKHR"));
    auto getStats = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
    if (!getProps || !getStats) return;
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = pipeline;
    uint32_t count = 0;
    getProps(device, &info, &count, nullptr);
    std::vector<VkPipelineExecutablePropertiesKHR> props(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    getProps(device, &info, &count, props.data());
    for (uint32_t e = 0; e < count; ++e) {
        VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        ei.pipeline = pipeline;
        ei.executableIndex = e;
        uint32_t n = 0;
        getStats(device, &ei, &n, nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> stats(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        getStats(device, &ei, &n, stats.data());
        std::string line;
        for (const auto& s : stats) {
            char buf[160];
            switch (s.format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                std::snprintf(buf, sizeof(buf), " %s=%u", s.name, s.value.b32);
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                std::snprintf(buf, sizeof(buf), " %s=%lld", s.name, static_cast<long long>(s.value.i64));
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                std::snprintf(buf, sizeof(buf), " %s=%llu", s.name, static_cast<unsigned long long>(s.value.u64));
                break;
            default:
                std::snprintf(buf, sizeof(buf), " %s=%.3f", s.name, s.value.f64);
                break;
            }
            line += buf;
        }
        LOG_INFO("pipeline stats [%s] %s:%s", label.c_str(), props[e].name, line.c_str());
    }
}

VkPipelineCache VulkanPipelineCache::forDevice(VkDevice device) {
    const VulkanPipelineCache* found = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_registryMutex);
        for (const auto& [dev, cache] : s_registry)
            if (dev == device) found = cache;
    }
    return found ? found->handle() : VK_NULL_HANDLE;
}

} // namespace bro::render
