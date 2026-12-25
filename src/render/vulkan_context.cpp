#include "render/vulkan_context.h"
#include "render/gpu_breadcrumbs.h"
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
    if (config_.enableValidation || trackAddresses()) {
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
        if (config_.enableValidation || trackAddresses()) {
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
    gpuBreadcrumbsInit(*this, bufferMarkers_);

    LOG_INFO("Vulkan: Initialized successfully on device: %s (Driver %u.%u.%u), API %u.%u%s%s",
             deviceProperties_.deviceName,
             VK_VERSION_MAJOR(deviceProperties_.driverVersion),
             VK_VERSION_MINOR(deviceProperties_.driverVersion),
             VK_VERSION_PATCH(deviceProperties_.driverVersion),
             VK_API_VERSION_MAJOR(apiVersion_), VK_API_VERSION_MINOR(apiVersion_),
             synchronization2_ ? ", synchronization2" : "",
             hasRayQuery() ? ", rayQuery" : "");
    return true;
}

void VulkanContext::cleanup() {
    cleaningUp_ = true;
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
        videoQueue_.drain();
        vkDeviceWaitIdle(device_);
        gpuBreadcrumbsShutdown(*this);
        compute_.shutdown();
        pipelineCache_.shutdown();
        frames_.shutdown();
        uploadQueue_.shutdown();
        hasUploadQueue_ = false;
        asyncCompute_.shutdown();
        hasAsyncCompute_ = false;
        videoQueue_.shutdown();
        hasVideoQueue_ = false;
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
    // WSI surface extensions the loader offers so we do not touch the window system's
    // state while the main thread is initializing it.
    std::vector<std::string> surfaceExtensions;
    if (!config_.headless) {
        if (preloading) {
            static constexpr const char* kCandidateSurfaceExts[] = {
                "VK_KHR_surface",
                "VK_KHR_wayland_surface",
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

    if ((config_.enableValidation || trackAddresses()) && hasExt(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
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
    if (res == VK_ERROR_LAYER_NOT_PRESENT && config_.enableValidation) {
        // Listed, but its library would not load (Homebrew's, unless
        // VK_LAYER_PATH names a manifest with the whole path).
        LOG_WARN("Vulkan: the validation layer is installed but would not load; going on without it");
        config_.enableValidation = false;
        createInfo.enabledLayerCount = 0;
        createInfo.ppEnabledLayerNames = nullptr;
        createInfo.pNext = nullptr;
        res = vkCreateInstance(&createInfo, nullptr, &instance_);
    }
    if (res != VK_SUCCESS) LOG_ERROR("Vulkan: vkCreateInstance failed (%d)", res);
    instanceExtensions_.assign(extensions.begin(), extensions.end());
    return res == VK_SUCCESS;
}

bool VulkanContext::setupDebugMessenger() {
    VkDebugUtilsMessengerCreateInfoEXT createInfo{};
    populateDebugMessengerCreateInfo(createInfo);
    return createDebugUtilsMessenger(instance_, &createInfo, nullptr, &debugMessenger_) == VK_SUCCESS;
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
#if defined(__APPLE__)
    // Host allocations imported as device memory: the pages a Metal tensor
    // wraps too (zero-copy with brotensor on unified memory).
    if (hasExtension(availExts, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
        enabledExtensions.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hostProps{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props2.pNext = &hostProps;
        vkGetPhysicalDeviceProperties2(physicalDevice_, &props2);
        hostPointerAlignment_ = hostProps.minImportedHostPointerAlignment;
        externalMemoryHost_ = hostPointerAlignment_ > 0;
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
    VkPhysicalDeviceVulkan13Features have13{};
    have13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features have12{};
    have12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    have12.pNext = &have13;
    VkPhysicalDeviceVulkan11Features have11{};
    have11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    have11.pNext = &have12;
    VkPhysicalDeviceFeatures2 have{};
    have.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    have.pNext = &have11;
    vkGetPhysicalDeviceFeatures2(physicalDevice_, &have);

    vulkan13Features.subgroupSizeControl = have13.subgroupSizeControl;
    // Workgroup sizes given by specialization constants (LocalSizeId).
    vulkan13Features.maintenance4 = have13.maintenance4;

    VkPhysicalDeviceVulkan12Features vulkan12Features{};
    vulkan12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vulkan12Features.timelineSemaphore = VK_TRUE;
    vulkan12Features.bufferDeviceAddress = have12.bufferDeviceAddress;
    vulkan12Features.storageBuffer8BitAccess = have12.storageBuffer8BitAccess;
    vulkan12Features.shaderBufferInt64Atomics = have12.shaderBufferInt64Atomics;
    vulkan12Features.shaderSharedInt64Atomics = have12.shaderSharedInt64Atomics;
    vulkan12Features.shaderFloat16 = have12.shaderFloat16;
    // WebGL's EXT_texture_mirror_clamp_to_edge.
    vulkan12Features.samplerMirrorClampToEdge = have12.samplerMirrorClampToEdge;
    samplerMirrorClampToEdge_ = have12.samplerMirrorClampToEdge == VK_TRUE;
    vulkan12Features.pNext = &vulkan13Features;

    VkPhysicalDeviceVulkan11Features vulkan11Features{};
    vulkan11Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    vulkan11Features.storageBuffer16BitAccess = have11.storageBuffer16BitAccess;
    vulkan11Features.uniformAndStorageBuffer16BitAccess = have11.uniformAndStorageBuffer16BitAccess;
    vulkan11Features.pNext = &vulkan12Features;

    VulkanComputeFeatures compute;
    compute.bufferDeviceAddress = have12.bufferDeviceAddress == VK_TRUE;
    compute.storageBuffer8Bit = have12.storageBuffer8BitAccess == VK_TRUE;
    compute.storageBuffer16Bit = have11.storageBuffer16BitAccess == VK_TRUE;
    compute.bufferInt64Atomics = have12.shaderBufferInt64Atomics == VK_TRUE;
    compute.sharedInt64Atomics = have12.shaderSharedInt64Atomics == VK_TRUE;
    compute.shaderInt64 = deviceFeatures_.shaderInt64 == VK_TRUE;
    compute.shaderInt16 = deviceFeatures_.shaderInt16 == VK_TRUE;
    compute.shaderFloat16 = have12.shaderFloat16 == VK_TRUE;
    compute.uniformBuffer16Bit = have11.uniformAndStorageBuffer16BitAccess == VK_TRUE;
    {
        VkPhysicalDeviceDriverProperties driverProps{};
        driverProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceSubgroupSizeControlProperties subgroupSizeProps{};
        subgroupSizeProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES;
        subgroupSizeProps.pNext = &driverProps;
        VkPhysicalDeviceIDProperties idProps{};
        idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        idProps.pNext = &subgroupSizeProps;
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
        // Work around Mesa RADV ACO wave64 instruction-scheduler miscompilation
        // on heavy compute shaders that spill SGPRs into LDS (and cut scratch
        // memory + enable RDNA3 VOPD dual-issue) via Vulkan 1.3 subgroupSizeControl.
        preferWave32Compute_ =
            (driverProps.driverID == VK_DRIVER_ID_MESA_RADV) &&
            (have13.subgroupSizeControl == VK_TRUE) &&
            (subgroupSizeProps.minSubgroupSize <= 32u) &&
            (subgroupSizeProps.maxSubgroupSize >= 32u) &&
            ((subgroupSizeProps.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0);
    }

    // Optional core features, each enabled where the device has it; the
    // accessors report what was enabled. WebGL is their main consumer:
    // vertex-stage stores carry transform feedback, the compression features
    // decide which compressed-texture extensions it offers.
    const VkPhysicalDeviceFeatures available = deviceFeatures_;
    VkPhysicalDeviceFeatures deviceFeatures{};
    deviceFeatures.robustBufferAccess = available.robustBufferAccess;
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
    // WebGPU's cube arrays, per-sample shading, dual-source-blending,
    // bgra8unorm-storage and primitive-index.
    deviceFeatures.imageCubeArray = available.imageCubeArray;
    deviceFeatures.sampleRateShading = available.sampleRateShading;
    deviceFeatures.dualSrcBlend = available.dualSrcBlend;
    deviceFeatures.shaderStorageImageWriteWithoutFormat = available.shaderStorageImageWriteWithoutFormat;
    deviceFeatures.shaderStorageImageReadWithoutFormat = available.shaderStorageImageReadWithoutFormat;
    deviceFeatures.geometryShader = available.geometryShader;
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
#ifdef VK_EXT_ROBUSTNESS_2_EXTENSION_NAME
    // Stricter out-of-bounds zero-return guarantees for untrusted WebGL/compute
    // shaders where supported by the device.
    VkPhysicalDeviceRobustness2FeaturesEXT robustness2Features{};
    robustness2Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    if (hasExtension(availExts, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME)) {
        probe(robustness2Features);
        if (!deviceFeatures.robustBufferAccess) {
            robustness2Features.robustBufferAccess2 = VK_FALSE;
        }
        robustness2Features.nullDescriptor = VK_FALSE;
        if (robustness2Features.robustBufferAccess2 || robustness2Features.robustImageAccess2) {
            enabledExtensions.push_back(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
        } else {
            chain = robustness2Features.pNext;
        }
    }
#endif
#ifdef VK_KHR_PRESENT_WAIT_EXTENSION_NAME
    VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures{};
    presentIdFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
    VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures{};
    presentWaitFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
    if (!config_.headless &&
        hasExtension(availExts, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
        hasExtension(availExts, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
        probe(presentIdFeatures);
        probe(presentWaitFeatures);
        if (presentIdFeatures.presentId && presentWaitFeatures.presentWait) {
            enabledExtensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
            enabledExtensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
            presentWait_ = true;
        } else {
            chain = presentIdFeatures.pNext;
        }
    }
#endif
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
    // What the driver knows of why a device was lost (vulkan_debug.h's deviceFault).
    VkPhysicalDeviceFaultFeaturesEXT faultFeatures{};
    faultFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT;
    if (hasExtension(availExts, VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
        probe(faultFeatures);
        faultFeatures.deviceFaultVendorBinary = VK_FALSE;
        if (faultFeatures.deviceFault) {
            enabledExtensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        } else {
            chain = faultFeatures.pNext;
        }
    }
    // Which pass a hung GPU was in (gpu_breadcrumbs.h).
    bufferMarkers_ = hasExtension(availExts, VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
    if (bufferMarkers_) enabledExtensions.push_back(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
    VkPhysicalDeviceAddressBindingReportFeaturesEXT bindingFeatures{};
    bindingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT;
    if (trackAddresses() && hasExtension(availExts, VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)) {
        probe(bindingFeatures);
        if (bindingFeatures.reportAddressBinding) {
            enabledExtensions.push_back(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
            LOG_INFO("Vulkan: GPU addresses are tracked");
        } else {
            chain = bindingFeatures.pNext;
        }
    }
    computeFeatures_ = compute;
    // Buffer memory carries device addresses, so any buffer made with
    // VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT has one.
    memoryPool_.setBufferDeviceAddress(compute.bufferDeviceAddress);
    // Hardware ray queries (VK_KHR_acceleration_structure + VK_KHR_ray_query).
    VkPhysicalDeviceAccelerationStructureFeaturesKHR accelFeatures{};
    accelFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{};
    rayQueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    bool wantRayQuery = false;
    bool wantPositionFetch = false;
#ifdef VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME
    VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR posFetchFeatures{};
    posFetchFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR;
#endif
    if (!isRayQueryDisabledByEnv() && compute.bufferDeviceAddress &&
        hasExtension(availExts, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) &&
        hasExtension(availExts, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
        hasExtension(availExts, VK_KHR_RAY_QUERY_EXTENSION_NAME)) {
        void* savedChain = chain;
        probe(accelFeatures);
        probe(rayQueryFeatures);
        if (accelFeatures.accelerationStructure && rayQueryFeatures.rayQuery) {
            accelFeatures.accelerationStructureCaptureReplay = VK_FALSE;
            accelFeatures.accelerationStructureIndirectBuild = VK_FALSE;
            accelFeatures.accelerationStructureHostCommands = VK_FALSE;
            accelFeatures.descriptorBindingAccelerationStructureUpdateAfterBind = VK_FALSE;
            enabledExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
            enabledExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
            enabledExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
            wantRayQuery = true;
#ifdef VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME
            if (hasExtension(availExts, VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME)) {
                probe(posFetchFeatures);
                if (posFetchFeatures.rayTracingPositionFetch) {
                    enabledExtensions.push_back(VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME);
                    wantPositionFetch = true;
                } else {
                    chain = posFetchFeatures.pNext;
                }
            }
#endif
        } else {
            chain = savedChain;
        }
    }
    if (hasExtension(availExts, "VK_KHR_portability_subset")) {
        probe(portabilityFeatures);
        imageView2DOn3D_ = portabilityFeatures.imageView2DOn3DImage == VK_TRUE;
        mutableComparisonSamplers_ = portabilityFeatures.mutableComparisonSamplers == VK_TRUE;
    }

    findVideoDecode(uniqueQueueFamilies, enabledExtensions);
#ifdef VK_KHR_video_decode_vp9
    VkPhysicalDeviceVideoDecodeVP9FeaturesKHR vp9Features{};
    vp9Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR;
    if (videoDecode_.codecs & VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR) {
        probe(vp9Features);
        if (!vp9Features.videoDecodeVP9) {
            chain = vp9Features.pNext;
            videoDecode_.codecs &= ~VkVideoCodecOperationFlagsKHR(VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR);
        }
    }
#endif
    if (videoDecode_.family >= 0) {
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueFamilyIndex = uint32_t(videoDecode_.family);
        q.queueCount = 1;
        q.pQueuePriorities = queuePriorities;
        queueCreateInfos.push_back(q);
    }

    VkDeviceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    createInfo.pNext = chain;
    createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
    createInfo.pQueueCreateInfos = queueCreateInfos.data();
    createInfo.pEnabledFeatures = &deviceFeatures;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensions.size());
    createInfo.ppEnabledExtensionNames = enabledExtensions.data();

    VkResult res;
    {
        DriverStartupWait driver;
        res = vkCreateDevice(physicalDevice_, &createInfo, nullptr, &device_);
    }
    if (res != VK_SUCCESS) {
        LOG_ERROR("Vulkan: vkCreateDevice failed (%d)", res);
        return false;
    }
    if (presentWait_) {
        vkWaitForPresentKHR_ = reinterpret_cast<PFN_vkWaitForPresentKHR>(
            vkGetDeviceProcAddr(device_, "vkWaitForPresentKHR"));
        if (!vkWaitForPresentKHR_) presentWait_ = false;
    }
    if (wantRayQuery) {
        loadVulkanRtDispatch(physicalDevice_, device_, wantPositionFetch, rt_);
    } else {
        rt_ = VulkanRtDispatch{};
    }
    deviceExtensions_.assign(enabledExtensions.begin(), enabledExtensions.end());

    vkGetDeviceQueue(device_, queueIndices_.graphicsFamily, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, queueIndices_.presentFamily, 0, &presentQueue_);
    vkGetDeviceQueue(device_, queueIndices_.computeFamily,
                     queueIndices_.computeFamily == queueIndices_.graphicsFamily ? 0 : computeQueueIndex_,
                     &computeQueue_);
    vkGetDeviceQueue(device_, queueIndices_.transferFamily, 0, &transferQueue_);
    if (videoDecode_.family >= 0) {
        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(device_, uint32_t(videoDecode_.family), 0, &queue);
        hasVideoQueue_ = videoQueue_.init(device_, queue, VK_NULL_HANDLE, uint32_t(videoDecode_.family));
        if (!hasVideoQueue_) videoQueue_.shutdown();
    }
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
