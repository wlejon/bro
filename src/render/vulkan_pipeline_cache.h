#pragma once

#include <vulkan/vulkan.h>
#include <cstddef>
#include <atomic>
#include <cstdint>
#include <future>
#include <mutex>
#include <string>
#include <vector>

namespace bro::render {

/// The device's VkPipelineCache, persisted across runs so a warm launch skips
/// the driver's shader compiles for every pipeline it has built before (the
/// scene's passes, WebGL programs, the presenter).
///
/// It lives in `<user cache dir>/pipeline-cache/` — beside bronze's code cache
/// (docs/code-cache.md) — one file per device + driver, named by the cache
/// UUID the driver reports, so two GPUs or a driver update never read each
/// other's data. The file is checked against the header the driver expects
/// (VkPipelineCacheHeaderVersionOne: vendor, device, UUID) before it is handed
/// over, since not every driver survives a foreign blob. It is written back at
/// device teardown when the cache grew, to a temporary file renamed into place,
/// so concurrent processes and crashes mid-write never leave a torn file.
///
/// BRO_PIPELINE_CACHE=0 keeps the cache in memory only; BRO_PIPELINE_CACHE_DIR
/// moves it. Deleting the directory is always safe.
class VulkanPipelineCache {
public:
    VulkanPipelineCache() = default;
    ~VulkanPipelineCache() = default;
    VulkanPipelineCache(const VulkanPipelineCache&) = delete;
    VulkanPipelineCache& operator=(const VulkanPipelineCache&) = delete;

    /// Create the cache for `device`, seeded from disk when a matching file
    /// exists, on a thread of its own: handle() waits for it. A cache that
    /// cannot be created at all leaves handle() null, which every
    /// vkCreate*Pipelines accepts.
    void init(VkDevice device, const VkPhysicalDeviceProperties& props);
    /// Write the cache back (if it grew) and destroy it. Before vkDestroyDevice.
    void shutdown();

    VkPipelineCache handle() const { wait(); return cache_; }

    /// The cache of the VulkanContext that owns `device`, for code that builds
    /// pipelines from a bare VkDevice (the scene's pipeline builder). Null for
    /// a device no context registered.
    static VkPipelineCache forDevice(VkDevice device);

    /// The file this device's cache persists to ("" when persistence is off).
    const std::string& path() const { return path_; }
    /// Bytes seeded from that file at init (0 for a cold start).
    size_t loadedBytes() const { wait(); return loadedSize_; }

private:
    void load();
    void wait() const;

    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    std::string path_;
    size_t loadedSize_ = 0;
    mutable std::future<void> pending_;
    mutable std::mutex waitMutex_;
    mutable std::atomic<bool> ready_{true};
};

/// BRO_VK_PIPELINE_STATS=1: the driver's statistics of every pipeline built
/// (VK_KHR_pipeline_executable_properties, enabled by VulkanContext when the
/// device has it): registers, instructions and the like per stage, logged as
/// each is created, under the name its builder gave it. A diagnostic for
/// shader cost (which variant is register-bound); off, nothing is captured.
struct PipelineStatisticEntry {
    std::string name;
    std::string description;
    double value = 0.0;
    bool isBool = false;
};

struct PipelineExecutableStats {
    std::string name;
    std::string description;
    uint32_t stages = 0;
    uint32_t subgroupSize = 0;
    std::vector<PipelineStatisticEntry> statistics;
};

bool pipelineStatsEnabled();
void setPipelineStatsEnabled(bool on);
bool pipelineExecutableCaptureEnabled();
void setPipelineExecutableCaptureEnabled(bool on);
/// VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR while executable capture or stats logging is enabled, else 0.
VkPipelineCreateFlags pipelineStatsFlags();
/// Log `pipeline`'s statistics under `label` (no-op while disabled).
void logPipelineStats(VkDevice device, VkPipeline pipeline, const std::string& label);
/// Query executable statistics for `pipeline` when VK_KHR_pipeline_executable_properties is available.
std::vector<PipelineExecutableStats> queryPipelineExecutableStats(VkDevice device, VkPipeline pipeline);

/// While one lives, a thread is waiting on the driver's start-up work: device
/// creation, or the pipeline cache's load (MoltenVK compiles the cache's
/// shader libraries as it reads them). With the OS's shader cache cold and
/// another process compiling beside it, macOS CI saw each take over 20 s.
/// The hang watchdog reports such a wait but does not end the process for it.
class DriverStartupWait {
public:
    DriverStartupWait();
    ~DriverStartupWait();
    DriverStartupWait(const DriverStartupWait&) = delete;
    DriverStartupWait& operator=(const DriverStartupWait&) = delete;
    static bool active();
};

/// Write `size` bytes to `path` through a per-process temp file renamed over
/// it, creating the directory: concurrent writers and a crash mid-write never
/// leave a torn file. False when it could not be written.
bool writeCacheFile(const std::string& path, const void* data, size_t size);

} // namespace bro::render
