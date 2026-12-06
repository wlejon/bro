#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "render/pci_link.h"
#include "util/exe_dir.h"
#include "platform/window.h"
#include "platform/window_system.h"
#include "util/log.h"

#include <vulkan/vulkan_beta.h>  // VkPhysicalDevicePortabilitySubsetFeaturesKHR

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

#ifdef __APPLE__
#include <sys/stat.h>
#endif

namespace bro::render {

namespace {

#ifdef __APPLE__
// A packaged bro carries its own Vulkan loader and MoltenVK
// (scripts/package-release.sh): vulkan/icd.d/MoltenVK_icd.json in the shipped
// data directory (beside bro-headless, or in Bro.app's Contents/Resources).
// Unless the environment already names the drivers, that one is the only
// driver the loader uses: a second MoltenVK (the Vulkan SDK's or Homebrew's)
// loaded into the same process duplicates its Objective-C classes, which the
// runtime warns may crash. It must be set before anything in the process makes
// an instance-level call — the loader scans for drivers on every one, and a
// MoltenVK it loads stays loaded — so it runs when this file is loaded, before
// main().
void useBundledMoltenVK() {
    if (std::getenv("VK_DRIVER_FILES") || std::getenv("VK_ICD_FILENAMES") ||
        std::getenv("VK_ADD_DRIVER_FILES"))
        return;
    const std::string icd = util::engineResourceDir() + "/vulkan/icd.d/MoltenVK_icd.json";
    struct stat st{};
    if (stat(icd.c_str(), &st) == 0) setenv("VK_DRIVER_FILES", icd.c_str(), 0);
}
[[maybe_unused]] const bool kBundledMoltenVK = (useBundledMoltenVK(), true);
#endif

const std::vector<const char*> kRequiredDeviceExtensions = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME
};

bool envFlag(const char* name) {
    const char* v = std::getenv(name);
    return v && (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "TRUE") == 0);
}

std::vector<VkExtensionProperties> deviceExtensions(VkPhysicalDevice dev) {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> exts(count);
    vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, exts.data());
    return exts;
}

bool hasExtension(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts)
        if (strcmp(e.extensionName, name) == 0) return true;
    return false;
}

struct DeviceFeatureSupport {
    bool dynamicRendering = false;
    bool synchronization2 = false;
    bool timelineSemaphore = false;
    bool demoteToHelperInvocation = false;   // core in 1.3 (brokernel's discard_fragment)
};

DeviceFeatureSupport queryFeatureSupport(VkPhysicalDevice dev) {
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.pNext = &f13;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(dev, &f2);
    return {f13.dynamicRendering == VK_TRUE, f13.synchronization2 == VK_TRUE,
            f12.timelineSemaphore == VK_TRUE, f13.shaderDemoteToHelperInvocation == VK_TRUE};
}

} // namespace

VulkanContext::VulkanContext(const VulkanContextConfig& config)
    : config_(config)
{
    // Environment overrides: BRO_VK_VALIDATION and BRO_VK_DEVICE.
    if (std::getenv("BRO_VK_VALIDATION")) config_.enableValidation = envFlag("BRO_VK_VALIDATION");
    if (const char* dev = std::getenv("BRO_VK_DEVICE")) config_.preferredDeviceIndex = std::atoi(dev);
}

VulkanContext::~VulkanContext() {
    cleanup();
}

bool VulkanContext::preloadInstance() {
    if (instance_ != VK_NULL_HANDLE) return true;
    if (!createInstance(/*preloading=*/true)) {
        return false;
    }
    if (config_.enableValidation) {
        setupDebugMessenger();
    }
    return true;
}

bool VulkanContext::init(platform::Window* presentTarget) {
    if (instance_ != VK_NULL_HANDLE && !config_.headless) {
        // Verify the preloaded instance covers every surface extension the
        // window system ended up choosing; recreate synchronously if not.
        const auto required = platform::windowSystem().vulkanInstanceExtensions();
        bool allPresent = !required.empty();
        for (const auto& req : required) {
            if (std::find(instanceExtensions_.begin(), instanceExtensions_.end(), req) ==
                instanceExtensions_.end()) {
                allPresent = false;
                break;
            }
        }
        if (!allPresent) {
            if (debugMessenger_ != VK_NULL_HANDLE) {
                destroyDebugUtilsMessenger(instance_, debugMessenger_, nullptr);
                debugMessenger_ = VK_NULL_HANDLE;
            }
            vkDestroyInstance(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
            instanceExtensions_.clear();
        }
    }

    if (instance_ == VK_NULL_HANDLE) {
        if (!createInstance(/*preloading=*/false)) {
            LOG_ERROR("Vulkan: Failed to create VkInstance");
            return false;
        }
        if (config_.enableValidation) {
            setupDebugMessenger();
        }
    }

    // Choose the device against a surface on the window it will present to,
    // so the present queue family is one that can. The probe surface goes
    // away again; the swapchain creates its own.
    VkSurfaceKHR probe = VK_NULL_HANDLE;
    if (presentTarget && !config_.headless &&
        !presentTarget->createVulkanSurface(instance_, &probe)) {
        LOG_ERROR("Vulkan: could not create a surface on the window");
        cleanup();
        return false;
    }
    uint8_t displayLuid[8];
    const bool knowsDisplay = probe != VK_NULL_HANDLE && presentTarget->displayAdapterLuid(displayLuid);
    const bool selected = selectPhysicalDevice(probe, knowsDisplay ? displayLuid : nullptr);
    if (probe != VK_NULL_HANDLE) vkDestroySurfaceKHR(instance_, probe, nullptr);
    if (!selected) {
        LOG_ERROR("Vulkan: Failed to select suitable physical device");
        cleanup();
        return false;
    }

    if (!createLogicalDevice()) {
        LOG_ERROR("Vulkan: Failed to create logical device");
        cleanup();
        return false;
    }

    if (!createCommandPool()) {
        LOG_ERROR("Vulkan: Failed to create command pool");
        cleanup();
        return false;
    }

    // A compute family apart from graphics: work submitted there runs beside
    // the frame's graphics (async compute).
    if (queueIndices_.computeFamily != queueIndices_.graphicsFamily &&
        computeQueue_ != VK_NULL_HANDLE) {
        if (asyncCompute_.init(device_, computeQueue_, VK_NULL_HANDLE,
                               static_cast<uint32_t>(queueIndices_.computeFamily))) {
            hasAsyncCompute_ = true;
            LOG_INFO("Vulkan: async compute on queue family %d", queueIndices_.computeFamily);
        } else {
            asyncCompute_.shutdown();
            LOG_WARN("Vulkan: no async compute queue; compute work records into the graphics stream");
        }
    }
    if (!queue_.init(device_, graphicsQueue_, presentQueue_,
                     static_cast<uint32_t>(queueIndices_.graphicsFamily)) ||
        !frames_.init(*this)) {
        LOG_ERROR("Vulkan: Failed to create the queue owner / frame ring");
        cleanup();
        return false;
    }
    // A transfer family apart from graphics: uploads copy there, beside the
    // frames, instead of in front of them on the graphics queue.
    if (queueIndices_.transferFamily >= 0 && queueIndices_.transferFamily != queueIndices_.graphicsFamily &&
        transferQueue_ != VK_NULL_HANDLE) {
        if (uploadQueue_.init(device_, transferQueue_, VK_NULL_HANDLE,
                              static_cast<uint32_t>(queueIndices_.transferFamily))) {
            hasUploadQueue_ = true;
        } else {
            uploadQueue_.shutdown();
            LOG_WARN("Vulkan: no upload queue on the transfer family; uploads copy on the graphics queue");
        }
    }
    pipelineCache_.init(device_, deviceProperties_);
    compute_.init(*this);

    LOG_INFO("Vulkan: Initialized successfully on device: %s (Driver %u.%u.%u), API %u.%u%s",
             deviceProperties_.deviceName,
             VK_VERSION_MAJOR(deviceProperties_.driverVersion),
             VK_VERSION_MINOR(deviceProperties_.driverVersion),
             VK_VERSION_PATCH(deviceProperties_.driverVersion),
             VK_API_VERSION_MAJOR(apiVersion_), VK_API_VERSION_MINOR(apiVersion_),
             synchronization2_ ? ", synchronization2" : "");
    return true;
}

void VulkanContext::cleanup() {
    if (device_ != VK_NULL_HANDLE) {
        // The driver's completion handlers done before anything they read
        // goes (the query pools: VulkanQueue::waitCompletionHandlers). Small
        // Worlds' headless game crashed on exit in MoltenVK's finishQueries.
        queue_.waitCompletionHandlers();
        if (hasUploadQueue_) uploadQueue_.waitCompletionHandlers();
        if (hasAsyncCompute_) asyncCompute_.waitCompletionHandlers();
        // The queues' threads make their last calls before the device-wide
        // wait (which needs every queue to itself).
        queue_.drain();
        uploadQueue_.drain();
        asyncCompute_.drain();
        vkDeviceWaitIdle(device_);
        compute_.shutdown();
        pipelineCache_.shutdown();
        frames_.shutdown();
        uploadQueue_.shutdown();
        hasUploadQueue_ = false;
        asyncCompute_.shutdown();
        hasAsyncCompute_ = false;
        queue_.shutdown();
        memoryPool_.cleanup(device_);
        samplers_.shutdown(device_);
    }

    if (commandPool_ != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device_, commandPool_, nullptr);
        commandPool_ = VK_NULL_HANDLE;
    }

    if (device_ != VK_NULL_HANDLE) {
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }

    if (debugMessenger_ != VK_NULL_HANDLE) {
        destroyDebugUtilsMessenger(instance_, debugMessenger_, nullptr);
        debugMessenger_ = VK_NULL_HANDLE;
    }

    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
}

bool VulkanContext::createInstance(bool preloading) {
    std::vector<const char*> validationLayers;
    if (config_.enableValidation) {
        validationLayers = getAvailableValidationLayers();
        if (validationLayers.empty() || !checkValidationLayerSupport(validationLayers)) {
            LOG_WARN("Vulkan: Validation layers requested, but not available on system");
            config_.enableValidation = false;
            validationLayers.clear();
        }
    }

    // bro is a Vulkan 1.3 application. A 1.0 loader has no
    // vkEnumerateInstanceVersion and cannot run it at all.
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    auto enumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(nullptr, "vkEnumerateInstanceVersion"));
    if (enumerateInstanceVersion) enumerateInstanceVersion(&loaderVersion);
    if (loaderVersion < VK_API_VERSION_1_3) {
        LOG_ERROR("Vulkan: the loader supports API %u.%u; bro needs Vulkan 1.3",
                  VK_API_VERSION_MAJOR(loaderVersion), VK_API_VERSION_MINOR(loaderVersion));
        return false;
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "Bro";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName = "BroEngine";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.apiVersion = VK_API_VERSION_1_3;

    std::vector<const char*> extensions;

    uint32_t availExtCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &availExtCount, nullptr);
    std::vector<VkExtensionProperties> availExts(availExtCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &availExtCount, availExts.data());
    auto hasExt = [&](const char* name) { return hasExtension(availExts, name); };

    // Windowed: the surface extensions the window system's windows need.
    // When preloading alongside window creation on a worker thread, enable all
    // WSI surface extensions the loader offers so we do not touch SDL video
    // state while the main thread is initializing it.
    std::vector<std::string> surfaceExtensions;
    if (!config_.headless) {
        if (preloading) {
            static constexpr const char* kCandidateSurfaceExts[] = {
                "VK_KHR_surface",
                "VK_KHR_wayland_surface",
                "VK_KHR_xcb_surface",
                "VK_KHR_xlib_surface",
                "VK_EXT_headless_surface",
                "VK_KHR_win32_surface",
                "VK_EXT_metal_surface",
                "VK_MVK_macos_surface",
            };
            for (const char* cand : kCandidateSurfaceExts) {
                if (hasExt(cand)) surfaceExtensions.emplace_back(cand);
            }
        } else {
            surfaceExtensions = platform::windowSystem().vulkanInstanceExtensions();
        }
        if (surfaceExtensions.empty()) {
            LOG_ERROR("Vulkan: the window system named no surface extensions");
            return false;
        }
        for (const auto& ext : surfaceExtensions) extensions.push_back(ext.c_str());
    }

    if (config_.enableValidation && hasExt(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    // MoltenVK portability on macOS
    bool enablePortability = false;
    if (hasExt(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        enablePortability = true;
    }

    for (const auto& ext : config_.extraInstanceExtensions) {
        if (hasExt(ext.c_str())) {
            extensions.push_back(ext.c_str());
        } else {
            LOG_WARN("Vulkan: requested instance extension %s is not available", ext.c_str());
        }
    }

    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;
    if (enablePortability) {
        createInfo.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    createInfo.ppEnabledExtensionNames = extensions.data();

    VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo{};
    // BRO_VK_SYNC_VALIDATION=1 adds the layer's synchronization validation
    // (hazards between commands and between submissions; several times
    // slower). The layer's own VK_KHRONOS_VALIDATION_VALIDATE_SYNC=1 does the
    // same without bro's help.
    const VkValidationFeatureEnableEXT syncFeature = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT validationFeatures{};
    if (config_.enableValidation) {
        createInfo.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
        createInfo.ppEnabledLayerNames = validationLayers.data();
        populateDebugMessengerCreateInfo(debugCreateInfo);
        debugCreateInfo.pNext = createInfo.pNext;
        createInfo.pNext = &debugCreateInfo;
        if (envFlag("BRO_VK_SYNC_VALIDATION")) {
            validationFeatures.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
            validationFeatures.enabledValidationFeatureCount = 1;
            validationFeatures.pEnabledValidationFeatures = &syncFeature;
            validationFeatures.pNext = createInfo.pNext;
            createInfo.pNext = &validationFeatures;
            LOG_INFO("Vulkan: synchronization validation on");
        }
    } else {
        createInfo.enabledLayerCount = 0;
    }

    VkResult res = vkCreateInstance(&createInfo, nullptr, &instance_);
    if (res != VK_SUCCESS) LOG_ERROR("Vulkan: vkCreateInstance failed (%d)", res);
    instanceExtensions_.assign(extensions.begin(), extensions.end());
    return res == VK_SUCCESS;
}

bool VulkanContext::setupDebugMessenger() {
    VkDebugUtilsMessengerCreateInfoEXT createInfo{};
    populateDebugMessengerCreateInfo(createInfo);
    return createDebugUtilsMessenger(instance_, &createInfo, nullptr, &debugMessenger_) == VK_SUCCESS;
}

VulkanQueueFamilyIndices VulkanContext::findQueueFamilies(VkPhysicalDevice device, VkSurfaceKHR surface) {
    VulkanQueueFamilyIndices indices;
    uint32_t queueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, queueFamilies.data());

    auto canPresent = [&](uint32_t i) {
        VkBool32 support = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &support);
        return support == VK_TRUE;
    };

    for (uint32_t i = 0; i < queueFamilyCount; ++i) {
        const auto& qf = queueFamilies[i];
        if ((qf.queueFlags & VK_QUEUE_GRAPHICS_BIT) && indices.graphicsFamily < 0) {
            indices.graphicsFamily = static_cast<int>(i);
        }
        // Compute: a family without graphics, whose queue runs beside the
        // graphics queue (async compute).
        if ((qf.queueFlags & VK_QUEUE_COMPUTE_BIT) && !(qf.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            indices.computeFamily < 0) {
            indices.computeFamily = static_cast<int>(i);
        }
        // Transfer: the copy engine (a transfer-only family) if there is one,
        // else any family without graphics, else graphics. A family without
        // graphics is what lets an upload's copy run beside the frames
        // (VulkanContext::uploadQueue).
        if (qf.queueFlags & VK_QUEUE_TRANSFER_BIT) {
            auto rank = [](VkQueueFlags f) {
                if (f & VK_QUEUE_GRAPHICS_BIT) return 0;
                return (f & VK_QUEUE_COMPUTE_BIT) ? 1 : 2;
            };
            if (indices.transferFamily < 0 ||
                rank(qf.queueFlags) > rank(queueFamilies[static_cast<uint32_t>(indices.transferFamily)].queueFlags)) {
                indices.transferFamily = static_cast<int>(i);
            }
        }
        if (surface != VK_NULL_HANDLE && indices.presentFamily < 0 && canPresent(i)) {
            indices.presentFamily = static_cast<int>(i);
        }
    }

    // Prefer presenting from the graphics family: one queue then does both.
    if (surface != VK_NULL_HANDLE && indices.graphicsFamily >= 0 &&
        canPresent(static_cast<uint32_t>(indices.graphicsFamily))) {
        indices.presentFamily = indices.graphicsFamily;
    }
    if (surface == VK_NULL_HANDLE) {
        indices.presentFamily = indices.graphicsFamily;
    }
    if (indices.transferFamily < 0) {
        indices.transferFamily = indices.graphicsFamily;
    }
    if (indices.computeFamily < 0) {
        indices.computeFamily = indices.graphicsFamily;
    }

    return indices;
}

bool VulkanContext::canPresentTo(VkSurfaceKHR surface) const {
    if (surface == VK_NULL_HANDLE || queueIndices_.presentFamily < 0) return false;
    VkBool32 support = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice_,
                                         static_cast<uint32_t>(queueIndices_.presentFamily),
                                         surface, &support);
    return support == VK_TRUE;
}

bool VulkanContext::deviceMeetsRequirements(VkPhysicalDevice dev,
                                            const VkPhysicalDeviceProperties& props) const {
    if (props.apiVersion < VK_API_VERSION_1_3) {
        LOG_INFO("Vulkan: skipping %s (API %u.%u; bro needs 1.3)", props.deviceName,
                 VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion));
        return false;
    }
    const DeviceFeatureSupport f = queryFeatureSupport(dev);
    if (!f.dynamicRendering || !f.timelineSemaphore) {
        LOG_INFO("Vulkan: skipping %s (dynamicRendering=%d timelineSemaphore=%d)", props.deviceName,
                 f.dynamicRendering, f.timelineSemaphore);
        return false;
    }
    // The plants' GPU plan draws each view's chunks indirectly from its own
    // first instance (scene_plants_gpu_plan.cpp).
    VkPhysicalDeviceFeatures core{};
    vkGetPhysicalDeviceFeatures(dev, &core);
    if (!core.drawIndirectFirstInstance) {
        LOG_INFO("Vulkan: skipping %s (no drawIndirectFirstInstance)", props.deviceName);
        return false;
    }
    // The land's fill stores its heights and the canopy's top as rg32f
    // (scene_mesh_drawer_land.cpp).
    if (!core.shaderStorageImageExtendedFormats) {
        LOG_INFO("Vulkan: skipping %s (no shaderStorageImageExtendedFormats)", props.deviceName);
        return false;
    }
    if (!config_.headless) {
        const auto exts = deviceExtensions(dev);
        for (const char* req : kRequiredDeviceExtensions) {
            if (!hasExtension(exts, req)) {
                LOG_INFO("Vulkan: skipping %s (no %s)", props.deviceName, req);
                return false;
            }
        }
    }
    return true;
}

bool VulkanContext::selectPhysicalDevice(VkSurfaceKHR compatibleSurface, const uint8_t* displayLuid) {
    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(instance_, &deviceCount, nullptr);
    if (deviceCount == 0) {
        LOG_ERROR("Vulkan: No physical devices with Vulkan support found");
        return false;
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(instance_, &deviceCount, devices.data());

    struct CandidateEntry {
        VkPhysicalDevice dev = VK_NULL_HANDLE;
        VulkanQueueFamilyIndices indices;
        VkPhysicalDeviceProperties props;
        DeviceCandidate candidate;
    };
    std::vector<CandidateEntry> candidates;

    for (uint32_t i = 0; i < deviceCount; ++i) {
        VkPhysicalDevice dev = devices[i];
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(dev, &props);

        if (config_.preferredDeviceIndex >= 0 && static_cast<int>(i) != config_.preferredDeviceIndex)
            continue;

        VulkanQueueFamilyIndices indices = findQueueFamilies(dev, compatibleSurface);
        if (!indices.isComplete(compatibleSurface != VK_NULL_HANDLE)) {
            LOG_INFO("Vulkan: skipping %s (no graphics%s queue family)", props.deviceName,
                     compatibleSurface != VK_NULL_HANDLE ? " or present" : "");
            continue;
        }
        if (!deviceMeetsRequirements(dev, props)) continue;

        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 1000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 500;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score += 200;
        else score += 100;

        const auto exts = deviceExtensions(dev);
        const bool hasPciBusInfo = hasExtension(exts, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME);
        PciLink link{};
        uint32_t domain = 0, bus = 0, devNum = 0, func = 0;
        if (hasPciBusInfo) {
            VkPhysicalDevicePCIBusInfoPropertiesEXT pciBusProps{};
            pciBusProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT;
            VkPhysicalDeviceProperties2 props2{};
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &pciBusProps;
            vkGetPhysicalDeviceProperties2(dev, &props2);

            domain = pciBusProps.pciDomain;
            bus = pciBusProps.pciBus;
            devNum = pciBusProps.pciDevice;
            func = pciBusProps.pciFunction;
            link = queryPciLink(domain, bus, devNum, func);
        }

        VkPhysicalDeviceMemoryProperties memProps{};
        vkGetPhysicalDeviceMemoryProperties(dev, &memProps);
        uint64_t vramBytes = 0;
        for (uint32_t h = 0; h < memProps.memoryHeapCount; ++h) {
            if (memProps.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                vramBytes += memProps.memoryHeaps[h].size;
            }
        }
        const uint64_t vramMB = vramBytes / (1024 * 1024);

        char pciBuf[32];
        if (hasPciBusInfo) {
            std::snprintf(pciBuf, sizeof(pciBuf), "%04x:%02x:%02x.%x", domain, bus, devNum, func);
        } else {
            std::snprintf(pciBuf, sizeof(pciBuf), "unknown");
        }

        char linkBuf[32];
        if (link.bandwidth() > 0.0) {
            std::snprintf(linkBuf, sizeof(linkBuf), "x%d @ %g GT/s", link.width, link.gtPerSec);
        } else {
            std::snprintf(linkBuf, sizeof(linkBuf), "unknown");
        }

        bool drivesDisplay = false;
        if (displayLuid) {
            VkPhysicalDeviceIDProperties idProps{};
            idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            VkPhysicalDeviceProperties2 props2{};
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &idProps;
            vkGetPhysicalDeviceProperties2(dev, &props2);
            drivesDisplay = idProps.deviceLUIDValid && std::memcmp(idProps.deviceLUID, displayLuid, VK_LUID_SIZE) == 0;
        }

        LOG_INFO("Vulkan: candidate %u: %s, PCI %s, link %s, %llu MB VRAM%s",
                 i, props.deviceName, pciBuf, linkBuf, static_cast<unsigned long long>(vramMB),
                 drivesDisplay ? ", drives the window's display" : "");

        candidates.push_back({dev, indices, props, {score, link.bandwidth(), vramBytes, i, drivesDisplay}});
    }

    if (candidates.empty()) {
        if (config_.preferredDeviceIndex >= 0)
            LOG_ERROR("Vulkan: device %d (BRO_VK_DEVICE) is missing or unsuitable",
                      config_.preferredDeviceIndex);
        else
            LOG_ERROR("Vulkan: Failed to find a suitable physical device");
        return false;
    }

    size_t bestIdx = 0;
    for (size_t c = 1; c < candidates.size(); ++c) {
        if (isDeviceCandidateBetter(candidates[c].candidate, candidates[bestIdx].candidate)) {
            bestIdx = c;
        }
    }
    const CandidateEntry& chosen = candidates[bestIdx];

    if (config_.preferredDeviceIndex >= 0) {
        LOG_INFO("Vulkan: selected device %u (%s) (forced by BRO_VK_DEVICE)",
                 chosen.candidate.index, chosen.props.deviceName);
    } else if (candidates.size() == 1) {
        LOG_INFO("Vulkan: selected device %u (%s): only suitable device",
                 chosen.candidate.index, chosen.props.deviceName);
    } else {
        size_t runnerUpIdx = (bestIdx == 0) ? 1 : 0;
        for (size_t c = 0; c < candidates.size(); ++c) {
            if (c == bestIdx) continue;
            if (runnerUpIdx == bestIdx || isDeviceCandidateBetter(candidates[c].candidate, candidates[runnerUpIdx].candidate)) {
                runnerUpIdx = c;
            }
        }
        const std::string reason = deviceCandidateSelectionReason(chosen.candidate, candidates[runnerUpIdx].candidate);
        LOG_INFO("Vulkan: selected device %u (%s): %s",
                 chosen.candidate.index, chosen.props.deviceName, reason.c_str());
    }

    physicalDevice_ = chosen.dev;
    queueIndices_ = chosen.indices;
    vkGetPhysicalDeviceProperties(physicalDevice_, &deviceProperties_);
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memoryProperties_);
    vkGetPhysicalDeviceFeatures(physicalDevice_, &deviceFeatures_);
    apiVersion_ = std::min<uint32_t>(VK_API_VERSION_1_3, deviceProperties_.apiVersion);  // what the instance asked for
    {
        VkPhysicalDeviceVulkan13Properties vk13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceMaintenance3Properties maintenance3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        if (apiVersion_ >= VK_API_VERSION_1_3) maintenance3.pNext = &vk13;
        VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props2.pNext = &maintenance3;
        vkGetPhysicalDeviceProperties2(physicalDevice_, &props2);
        if (maintenance3.maxMemoryAllocationSize > 0) maxAllocationSize_ = maintenance3.maxMemoryAllocationSize;
        if (apiVersion_ >= VK_API_VERSION_1_3 && vk13.maxBufferSize > 0) {
            maxAllocationSize_ = std::min(maxAllocationSize_, vk13.maxBufferSize);
        }
        if (deviceProperties_.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            maxAllocationSize_ = std::min<VkDeviceSize>(maxAllocationSize_, 1ull << 30);
        }
    }
    return true;
}

bool VulkanContext::createLogicalDevice() {
    std::set<int> uniqueQueueFamilies = {
        queueIndices_.graphicsFamily,
        queueIndices_.presentFamily,
        queueIndices_.computeFamily,
        queueIndices_.transferFamily
    };

    // A compute family apart from graphics that is also the transfer family
    // (no copy-only family) gives the async compute queue its second queue:
    // two queue owners must never share a VkQueue. With one queue there, no
    // async compute.
    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> familyProps(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &familyCount, familyProps.data());
    const int computeFamily = queueIndices_.computeFamily;
    bool computeApart = computeFamily >= 0 && computeFamily != queueIndices_.graphicsFamily &&
                        computeFamily != queueIndices_.presentFamily;
    computeQueueIndex_ = 0;
    if (computeApart && computeFamily == queueIndices_.transferFamily) {
        if (familyProps[static_cast<uint32_t>(computeFamily)].queueCount >= 2) computeQueueIndex_ = 1;
        else computeApart = false;
    }
    if (!computeApart) queueIndices_.computeFamily = queueIndices_.graphicsFamily;

    std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
    const float queuePriorities[2] = {1.0f, 1.0f};
    for (int queueFamily : uniqueQueueFamilies) {
        if (queueFamily < 0) continue;
        VkDeviceQueueCreateInfo queueCreateInfo{};
        queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueCreateInfo.queueFamilyIndex = static_cast<uint32_t>(queueFamily);
        queueCreateInfo.queueCount = computeApart && queueFamily == computeFamily ? computeQueueIndex_ + 1 : 1;
        queueCreateInfo.pQueuePriorities = queuePriorities;
        queueCreateInfos.push_back(queueCreateInfo);
    }

    const auto availExts = deviceExtensions(physicalDevice_);
    std::vector<const char*> enabledExtensions;
    if (!config_.headless) {
        for (const char* ext : kRequiredDeviceExtensions) enabledExtensions.push_back(ext);
    }
    // MoltenVK: a portability-subset device must enable the extension.
    if (hasExtension(availExts, "VK_KHR_portability_subset")) {
        enabledExtensions.push_back("VK_KHR_portability_subset");
    }
    for (const auto& ext : config_.extraDeviceExtensions) {
        if (hasExtension(availExts, ext.c_str())) {
            enabledExtensions.push_back(ext.c_str());
        } else {
            LOG_WARN("Vulkan: requested device extension %s is not available", ext.c_str());
        }
    }

#if defined(__linux__)
    auto enableDeviceIfAvailable = [&](const char* ext) {
        if (hasExtension(availExts, ext)) {
            if (std::find_if(enabledExtensions.begin(), enabledExtensions.end(),
                             [ext](const char* e) { return std::strcmp(e, ext) == 0; }) == enabledExtensions.end()) {
                enabledExtensions.push_back(ext);
            }
        }
    };
    enableDeviceIfAvailable(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
    enableDeviceIfAvailable(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    externalMemory_ = hasExtension(availExts, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME) &&
                      hasExtension(availExts, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    enableDeviceIfAvailable(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    enableDeviceIfAvailable(VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
    enableDeviceIfAvailable(VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
#endif
#if defined(_WIN32)
    // D3D11 textures imported as images: a remote viewer's decoded pictures
    // (render/remote_picture.h). Named by string so no platform header is
    // needed here.
    if (hasExtension(availExts, "VK_KHR_external_memory")) {
        enabledExtensions.push_back("VK_KHR_external_memory");
    }
    if (hasExtension(availExts, "VK_KHR_external_memory_win32")) {
        enabledExtensions.push_back("VK_KHR_external_memory_win32");
        externalMemoryWin32_ = true;
        externalMemory_ = hasExtension(availExts, "VK_KHR_external_memory");
    }
#endif

    // Selection guaranteed dynamicRendering and timelineSemaphore;
    // synchronization2 is enabled only where the device has it.
    const DeviceFeatureSupport support = queryFeatureSupport(physicalDevice_);
    synchronization2_ = support.synchronization2;

    VkPhysicalDeviceVulkan13Features vulkan13Features{};
    vulkan13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vulkan13Features.dynamicRendering = VK_TRUE;
    vulkan13Features.synchronization2 = synchronization2_ ? VK_TRUE : VK_FALSE;
    vulkan13Features.shaderDemoteToHelperInvocation = support.demoteToHelperInvocation ? VK_TRUE : VK_FALSE;

    // Compute features (VulkanComputeFeatures): what SPIR-V compiled outside
    // bro asks for (brokernel's kernels reach their buffers by address and
    // compute in 64-bit), each enabled where the device has it.
    VkPhysicalDeviceVulkan12Features have12{};
    have12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceVulkan11Features have11{};
    have11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    have11.pNext = &have12;
    VkPhysicalDeviceFeatures2 have{};
    have.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    have.pNext = &have11;
    vkGetPhysicalDeviceFeatures2(physicalDevice_, &have);

    VkPhysicalDeviceVulkan12Features vulkan12Features{};
    vulkan12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vulkan12Features.timelineSemaphore = VK_TRUE;
    vulkan12Features.bufferDeviceAddress = have12.bufferDeviceAddress;
    vulkan12Features.storageBuffer8BitAccess = have12.storageBuffer8BitAccess;
    vulkan12Features.shaderBufferInt64Atomics = have12.shaderBufferInt64Atomics;
    vulkan12Features.shaderSharedInt64Atomics = have12.shaderSharedInt64Atomics;
    // WebGL's EXT_texture_mirror_clamp_to_edge.
    vulkan12Features.samplerMirrorClampToEdge = have12.samplerMirrorClampToEdge;
    samplerMirrorClampToEdge_ = have12.samplerMirrorClampToEdge == VK_TRUE;
    vulkan12Features.pNext = &vulkan13Features;

    VkPhysicalDeviceVulkan11Features vulkan11Features{};
    vulkan11Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    vulkan11Features.storageBuffer16BitAccess = have11.storageBuffer16BitAccess;
    vulkan11Features.pNext = &vulkan12Features;

    VulkanComputeFeatures compute;
    compute.bufferDeviceAddress = have12.bufferDeviceAddress == VK_TRUE;
    compute.storageBuffer8Bit = have12.storageBuffer8BitAccess == VK_TRUE;
    compute.storageBuffer16Bit = have11.storageBuffer16BitAccess == VK_TRUE;
    compute.bufferInt64Atomics = have12.shaderBufferInt64Atomics == VK_TRUE;
    compute.sharedInt64Atomics = have12.shaderSharedInt64Atomics == VK_TRUE;
    compute.shaderInt64 = deviceFeatures_.shaderInt64 == VK_TRUE;
    compute.shaderInt16 = deviceFeatures_.shaderInt16 == VK_TRUE;
    {
        VkPhysicalDeviceIDProperties idProps{};
        idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceSubgroupProperties subgroup{};
        subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        subgroup.pNext = &idProps;
        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props.pNext = &subgroup;
        vkGetPhysicalDeviceProperties2(physicalDevice_, &props);
        std::memcpy(deviceUUID_, idProps.deviceUUID, sizeof(deviceUUID_));
        const bool inCompute = (subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0;
        compute.subgroupBasic = inCompute && (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT);
        compute.subgroupShuffle = inCompute && (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT);
        compute.subgroupSize = subgroup.subgroupSize;
    }

    // Optional core features, each enabled where the device has it; the
    // accessors report what was enabled. WebGL is their main consumer:
    // vertex-stage stores carry transform feedback, the compression features
    // decide which compressed-texture extensions it offers.
    const VkPhysicalDeviceFeatures available = deviceFeatures_;
    VkPhysicalDeviceFeatures deviceFeatures{};
    deviceFeatures.samplerAnisotropy = available.samplerAnisotropy;
    deviceFeatures.wideLines = available.wideLines;
    deviceFeatures.largePoints = available.largePoints;
    deviceFeatures.vertexPipelineStoresAndAtomics = available.vertexPipelineStoresAndAtomics;
    deviceFeatures.fragmentStoresAndAtomics = available.fragmentStoresAndAtomics;
    deviceFeatures.textureCompressionBC = available.textureCompressionBC;
    deviceFeatures.textureCompressionETC2 = available.textureCompressionETC2;
    deviceFeatures.textureCompressionASTC_LDR = available.textureCompressionASTC_LDR;
    deviceFeatures.occlusionQueryPrecise = available.occlusionQueryPrecise;
    deviceFeatures.fullDrawIndexUint32 = available.fullDrawIndexUint32;
    deviceFeatures.depthBiasClamp = available.depthBiasClamp;
    // WebGL's EXT_depth_clamp and WEBGL_polygon_mode.
    deviceFeatures.depthClamp = available.depthClamp;
    deviceFeatures.fillModeNonSolid = available.fillModeNonSolid;
    deviceFeatures.independentBlend = available.independentBlend;
    deviceFeatures.shaderClipDistance = available.shaderClipDistance;
    deviceFeatures.pipelineStatisticsQuery = available.pipelineStatisticsQuery;
    // Required (deviceMeetsRequirements): the plants' indirect draws, the
    // land's rg32f fill.
    deviceFeatures.drawIndirectFirstInstance = VK_TRUE;
    deviceFeatures.shaderStorageImageExtendedFormats = VK_TRUE;
    deviceFeatures.shaderInt64 = available.shaderInt64;
    deviceFeatures.shaderInt16 = available.shaderInt16;
    deviceFeatures_ = deviceFeatures;

    // Instanced-attribute divisors other than 0 and 1, and primitive restart
    // for list topologies (WebGL 2 restarts every indexed draw).
    void* chain = &vulkan11Features;
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divisorFeatures{};
    divisorFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT;
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT restartFeatures{};
    restartFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT;
    // MoltenVK: the portability subset's features must be enabled to be
    // relied on (mutable comparison samplers, triangle fans, ...).
    VkPhysicalDevicePortabilitySubsetFeaturesKHR portabilityFeatures{};
    // The enum is behind VK_ENABLE_BETA_EXTENSIONS in vulkan_core.h.
    portabilityFeatures.sType = static_cast<VkStructureType>(1000163000);
    auto probe = [&](auto& features) {
        VkPhysicalDeviceFeatures2 f2{};
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f2.pNext = &features;
        vkGetPhysicalDeviceFeatures2(physicalDevice_, &f2);
        features.pNext = chain;
        chain = &features;
    };
    if (hasExtension(availExts, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME)) {
        probe(divisorFeatures);
        if (divisorFeatures.vertexAttributeInstanceRateDivisor) {
            enabledExtensions.push_back(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
            vertexAttributeDivisor_ = true;
        }
        divisorFeatures.vertexAttributeInstanceRateZeroDivisor = VK_FALSE;
        if (!vertexAttributeDivisor_) chain = divisorFeatures.pNext;
    }
    if (hasExtension(availExts, VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME)) {
        probe(restartFeatures);
        if (restartFeatures.primitiveTopologyListRestart) {
            enabledExtensions.push_back(VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME);
            listRestart_ = true;
        }
        restartFeatures.primitiveTopologyPatchListRestart = VK_FALSE;
        if (!listRestart_) chain = restartFeatures.pNext;
    }
    // VK_KHR_pipeline_executable_properties: enabled whenever the device
    // supports it (unless BRO_VK_PIPELINE_STATS=0) so kernel.stats() and
    // node.shaderStats() can query driver executable statistics; BRO_VK_PIPELINE_STATS=1
    // also logs every pipeline's statistics as it is built.
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR statsFeatures{};
    statsFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
    const char* statsEnv = std::getenv("BRO_VK_PIPELINE_STATS");
    const bool statsDisabled = (statsEnv && std::strcmp(statsEnv, "0") == 0);
    if (!statsDisabled && hasExtension(availExts, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
        probe(statsFeatures);
        if (statsFeatures.pipelineExecutableInfo) {
            enabledExtensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
            setPipelineExecutableCaptureEnabled(true);
            if (statsEnv && *statsEnv && *statsEnv != '0') {
                setPipelineStatsEnabled(true);
            }
        } else {
            chain = statsFeatures.pNext;
        }
    }
    // Float atomic adds in compute (VulkanComputeFeatures).
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomicFloatFeatures{};
    atomicFloatFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
    if (hasExtension(availExts, VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME)) {
        probe(atomicFloatFeatures);
        compute.bufferFloat32AtomicAdd = atomicFloatFeatures.shaderBufferFloat32AtomicAdd == VK_TRUE;
        compute.sharedFloat32AtomicAdd = atomicFloatFeatures.shaderSharedFloat32AtomicAdd == VK_TRUE;
        // f32 only: GPU code has no f64.
        atomicFloatFeatures.shaderBufferFloat64Atomics = VK_FALSE;
        atomicFloatFeatures.shaderBufferFloat64AtomicAdd = VK_FALSE;
        atomicFloatFeatures.shaderSharedFloat64Atomics = VK_FALSE;
        atomicFloatFeatures.shaderSharedFloat64AtomicAdd = VK_FALSE;
        if (compute.bufferFloat32AtomicAdd || compute.sharedFloat32AtomicAdd) {
            enabledExtensions.push_back(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);
        } else {
            chain = atomicFloatFeatures.pNext;
        }
    }
    // The subgroup clock, read by a profiled shader stage (scene.profileShaders).
    VkPhysicalDeviceShaderClockFeaturesKHR clockFeatures{};
    clockFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR;
    if (hasExtension(availExts, VK_KHR_SHADER_CLOCK_EXTENSION_NAME)) {
        probe(clockFeatures);
        compute.shaderSubgroupClock = clockFeatures.shaderSubgroupClock == VK_TRUE;
        clockFeatures.shaderDeviceClock = VK_FALSE;
        if (compute.shaderSubgroupClock) {
            enabledExtensions.push_back(VK_KHR_SHADER_CLOCK_EXTENSION_NAME);
        } else {
            chain = clockFeatures.pNext;
        }
    }
    computeFeatures_ = compute;
    // Buffer memory carries device addresses, so any buffer made with
    // VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT has one.
    memoryPool_.setBufferDeviceAddress(compute.bufferDeviceAddress);
    if (hasExtension(availExts, "VK_KHR_portability_subset")) {
        probe(portabilityFeatures);
        imageView2DOn3D_ = portabilityFeatures.imageView2DOn3DImage == VK_TRUE;
        mutableComparisonSamplers_ = portabilityFeatures.mutableComparisonSamplers == VK_TRUE;
    }

    VkDeviceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    createInfo.pNext = chain;
    createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
    createInfo.pQueueCreateInfos = queueCreateInfos.data();
    createInfo.pEnabledFeatures = &deviceFeatures;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensions.size());
    createInfo.ppEnabledExtensionNames = enabledExtensions.data();

    VkResult res = vkCreateDevice(physicalDevice_, &createInfo, nullptr, &device_);
    if (res != VK_SUCCESS) {
        LOG_ERROR("Vulkan: vkCreateDevice failed (%d)", res);
        return false;
    }
    deviceExtensions_.assign(enabledExtensions.begin(), enabledExtensions.end());

    vkGetDeviceQueue(device_, queueIndices_.graphicsFamily, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, queueIndices_.presentFamily, 0, &presentQueue_);
    vkGetDeviceQueue(device_, queueIndices_.computeFamily,
                     queueIndices_.computeFamily == queueIndices_.graphicsFamily ? 0 : computeQueueIndex_,
                     &computeQueue_);
    vkGetDeviceQueue(device_, queueIndices_.transferFamily, 0, &transferQueue_);
    return true;
}

bool VulkanContext::createCommandPool() {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = queueIndices_.graphicsFamily;

    return vkCreateCommandPool(device_, &poolInfo, nullptr, &commandPool_) == VK_SUCCESS;
}

} // namespace bro::render
