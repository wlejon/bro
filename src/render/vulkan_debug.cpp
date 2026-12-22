#include "render/vulkan_debug.h"
#include "util/log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>

namespace bro::render {

namespace {

const std::vector<const char*> kCandidateValidationLayers = {
    "VK_LAYER_KHRONOS_validation",
    "VK_LAYER_KHR_validation"
};

std::atomic<uint32_t> gErrorCount{0};
std::atomic<uint32_t> gKnownErrorCount{0};

// What the driver reported of GPU addresses, in order (trackAddresses).
struct Bound {
    VkDeviceAddress at;
    VkDeviceSize size;
    VkObjectType type;
    uint64_t handle;
    std::string name;
    bool given;       // else taken back
    double ms;
};
std::mutex gBoundMutex;
std::vector<Bound> gBound;
// Null but while addresses are tracked.
std::atomic<PFN_vkCmdBeginDebugUtilsLabelEXT> gBeginLabel{nullptr};
std::atomic<PFN_vkCmdEndDebugUtilsLabelEXT> gEndLabel{nullptr};
double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// Message ids listed in $BRO_VK_VALIDATION_KNOWN, read once.
const std::set<std::string>& knownMessageIds() {
    static std::set<std::string> ids;
    static std::once_flag once;
    std::call_once(once, [] {
        const char* path = std::getenv("BRO_VK_VALIDATION_KNOWN");
        if (!path || !*path) return;
        std::ifstream in(path);
        if (!in) {
            LOG_WARN("BRO_VK_VALIDATION_KNOWN: cannot read %s", path);
            return;
        }
        std::string line;
        while (std::getline(in, line)) {
            const size_t hash = line.find('#');
            if (hash != std::string::npos) line.resize(hash);
            const size_t b = line.find_first_not_of(" \t\r");
            const size_t e = line.find_last_not_of(" \t\r");
            if (b != std::string::npos) ids.insert(line.substr(b, e - b + 1));
        }
    });
    return ids;
}

} // namespace

uint32_t vulkanValidationErrorCount() {
    return gErrorCount.load(std::memory_order_relaxed);
}

uint32_t vulkanKnownValidationErrorCount() {
    return gKnownErrorCount.load(std::memory_order_relaxed);
}

bool checkValidationLayerSupport(const std::vector<const char*>& requestedLayers) {
    if (requestedLayers.empty()) return false;

    uint32_t layerCount = 0;
    if (vkEnumerateInstanceLayerProperties(&layerCount, nullptr) != VK_SUCCESS || layerCount == 0) {
        return false;
    }
    std::vector<VkLayerProperties> availableLayers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data());

    for (const char* layerName : requestedLayers) {
        bool layerFound = false;
        for (const auto& layerProperties : availableLayers) {
            if (strcmp(layerName, layerProperties.layerName) == 0) {
                layerFound = true;
                break;
            }
        }
        if (!layerFound) return false;
    }
    return true;
}

std::vector<const char*> getAvailableValidationLayers() {
    uint32_t layerCount = 0;
    if (vkEnumerateInstanceLayerProperties(&layerCount, nullptr) != VK_SUCCESS || layerCount == 0) {
        return {};
    }
    std::vector<VkLayerProperties> availableLayers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data());

    std::vector<const char*> foundLayers;
    for (const char* candidate : kCandidateValidationLayers) {
        for (const auto& layerProperties : availableLayers) {
            if (strcmp(candidate, layerProperties.layerName) == 0) {
                foundLayers.push_back(candidate);
                return foundLayers; // Primary validation layer found
            }
        }
    }
    return foundLayers;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
    void* userData)
{
    (void)userData;
    if (type & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT) {
        const auto* next = callbackData ? static_cast<const VkBaseInStructure*>(callbackData->pNext) : nullptr;
        while (next && next->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT) next = next->pNext;
        if (next) {
            const auto& b = *reinterpret_cast<const VkDeviceAddressBindingCallbackDataEXT*>(next);
            Bound r{b.baseAddress, b.size, VK_OBJECT_TYPE_UNKNOWN, 0, {}, b.bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT, nowMs()};
            if (callbackData->objectCount > 0) {
                r.type = callbackData->pObjects[0].objectType;
                r.handle = callbackData->pObjects[0].objectHandle;
                if (callbackData->pObjects[0].pObjectName) r.name = callbackData->pObjects[0].pObjectName;
            }
            std::lock_guard<std::mutex> lock(gBoundMutex);
            gBound.push_back(std::move(r));
        }
        return VK_FALSE;
    }
    const char* typeStr = "General";
    if (type & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) {
        typeStr = "Validation";
    } else if (type & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) {
        typeStr = "Performance";
    }

    const char* msgId = (callbackData && callbackData->pMessageIdName) ? callbackData->pMessageIdName : "VUID-General";
    const char* msg = (callbackData && callbackData->pMessage) ? callbackData->pMessage : "";

    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        if (knownMessageIds().count(msgId)) {
            gKnownErrorCount.fetch_add(1, std::memory_order_relaxed);
            LOG_WARN("[Vulkan %s KNOWN] [%s] %s", typeStr, msgId, msg);
            return VK_FALSE;
        }
        // The loader's own trouble (a layer or driver it could not load) is
        // not a finding of the validation layer's.
        if (std::strcmp(msgId, "Loader Message") != 0) gErrorCount.fetch_add(1, std::memory_order_relaxed);
        LOG_ERROR("[Vulkan %s ERROR] [%s] %s", typeStr, msgId, msg);
    } else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        LOG_WARN("[Vulkan %s WARNING] [%s] %s", typeStr, msgId, msg);
    } else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
        LOG_INFO("[Vulkan %s INFO] [%s] %s", typeStr, msgId, msg);
    }

    return VK_FALSE;
}

void populateDebugMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT& createInfo) {
    createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;

    VkDebugUtilsMessageSeverityFlagsEXT severity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;

    if (const char* v = std::getenv("BRO_VK_VERBOSE_VALIDATION")) {
        if (strcmp(v, "1") == 0 || strcmp(v, "true") == 0) {
            severity |= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
                        VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
        }
    }

    createInfo.messageSeverity = severity;
    createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    if (trackAddresses()) {
        createInfo.messageSeverity |= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
        createInfo.messageType |= VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT;
    }
    createInfo.pfnUserCallback = debugCallback;
}

bool trackAddresses() {
    static const bool on = [] {
        const char* v = std::getenv("BRO_VK_ADDRESSES");
        return v && strcmp(v, "1") == 0;
    }();
    return on;
}

void noteBound(uint64_t handle, VkDeviceSize offset, VkDeviceSize size, const std::string& what) {
    if (!trackAddresses()) return;
    std::lock_guard<std::mutex> lock(gBoundMutex);
    for (auto it = gBound.rbegin(); it != gBound.rend(); ++it) {
        if (it->handle != handle || !it->given) continue;
        it->at += offset;
        it->size = size;
        it->name = what;
        LOG_INFO("Vulkan address 0x%llx, %llu bytes: %s", static_cast<unsigned long long>(it->at),
                 static_cast<unsigned long long>(size), what.c_str());
        return;
    }
}

void noteBuffer(VkDeviceAddress at, VkDeviceSize size, uint64_t handle, bool given) {
    if (!trackAddresses()) return;
    std::lock_guard<std::mutex> lock(gBoundMutex);
    gBound.push_back({at, size, VK_OBJECT_TYPE_BUFFER, handle, {}, given, nowMs()});
}

void noteMemoryFreed(VkDeviceMemory memory, VkDeviceSize size) {
    if (!trackAddresses()) return;
    uint64_t handle = 0;
    static_assert(sizeof(memory) <= sizeof(handle));
    std::memcpy(&handle, &memory, sizeof(memory));
    std::lock_guard<std::mutex> lock(gBoundMutex);
    gBound.push_back({0, size, VK_OBJECT_TYPE_DEVICE_MEMORY, handle, "memory freed", false, nowMs()});
}

void beginGpuLabel(VkCommandBuffer cmd, const char* name) {
    const auto begin = gBeginLabel.load(std::memory_order_relaxed);
    if (!begin || !name) return;
    VkDebugUtilsLabelEXT label{};
    label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    label.pLabelName = name;
    begin(cmd, &label);
}

void endGpuLabel(VkCommandBuffer cmd) {
    if (const auto end = gEndLabel.load(std::memory_order_relaxed)) end(cmd);
}

namespace {
// Every report so far, in a file; returns what to say of it.
std::string writeBound() {
    std::error_code ec;
    const auto path = std::filesystem::temp_directory_path(ec) /
                      ("bro-vk-addresses-" + std::to_string(static_cast<long long>(std::time(nullptr))) + "-" +
                       std::to_string(reinterpret_cast<uintptr_t>(&gBound) >> 12 & 0xffff) + ".txt");
    std::ofstream out(path);
    if (ec || !out) return {};
    std::lock_guard<std::mutex> lock(gBoundMutex);
    const double now = nowMs();
    char buf[200];
    for (const Bound& b : gBound) {
        std::snprintf(buf, sizeof buf, "%llu %llu %s %.1f ms ago, object type %d 0x%llx %s\n",
                      static_cast<unsigned long long>(b.at), static_cast<unsigned long long>(b.size),
                      b.given ? "given" : "taken back", now - b.ms, static_cast<int>(b.type),
                      static_cast<unsigned long long>(b.handle), b.name.c_str());
        out << buf;
    }
    return "; who held which address is in " + path.string();
}

// Who held `address`: the last reports that cover it, newest first, and the
// nearest thing below and above it.
std::string whoseAddress(VkDeviceAddress address) {
    std::lock_guard<std::mutex> lock(gBoundMutex);
    const double now = nowMs();
    std::string out;
    char buf[256];
    int told = 0;
    const auto tell = [&](const char* how, const Bound& b) {
        std::snprintf(buf, sizeof buf, "\n    %s: object type %d 0x%llx \"%s\" at 0x%llx, %llu bytes, %s %.1f ms ago", how,
                      static_cast<int>(b.type), static_cast<unsigned long long>(b.handle), b.name.c_str(),
                      static_cast<unsigned long long>(b.at), static_cast<unsigned long long>(b.size),
                      b.given ? "given" : "taken back", now - b.ms);
        out += buf;
    };
    for (auto it = gBound.rbegin(); it != gBound.rend() && told < 16; ++it)
        if (address >= it->at && address < it->at + it->size) { tell("holds it", *it); ++told; }
    const Bound* below = nullptr;
    const Bound* above = nullptr;
    for (const Bound& b : gBound) {
        if (b.at + b.size <= address && (!below || b.at + b.size >= below->at + below->size)) below = &b;
        if (b.at > address && (!above || b.at <= above->at)) above = &b;
    }
    if (below) tell("next below", *below);
    if (above) tell("next above", *above);
    const size_t last = gBound.size() > 14 ? gBound.size() - 14 : 0;
    for (size_t i = last; i < gBound.size(); ++i) tell("of the last", gBound[i]);
    std::snprintf(buf, sizeof buf, "\n    (of %zu reports)", gBound.size());
    return out + buf;
}
} // namespace

std::string deviceFault(VkDevice device) {
    // (Null where the extension is not enabled.)
    const auto get = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(
        vkGetDeviceProcAddr(device, "vkGetDeviceFaultInfoEXT"));
    if (!get) return trackAddresses() ? writeBound() : std::string();
    VkDeviceFaultCountsEXT counts{};
    counts.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT;
    if (get(device, &counts, nullptr) != VK_SUCCESS) return {};
    std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
    std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
    VkDeviceFaultInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT;
    info.pAddressInfos = addresses.data();
    info.pVendorInfos = vendor.data();
    counts.vendorBinarySize = 0;
    const VkResult res = get(device, &counts, &info);
    if (res != VK_SUCCESS && res != VK_INCOMPLETE) return {};
    std::string out = std::string(": the driver says \"") + info.description + "\"";
    char buf[160];
    for (uint32_t i = 0; i < counts.addressInfoCount; ++i) {
        const VkDeviceFaultAddressInfoEXT& a = addresses[i];
        const char* how = "an address";
        switch (a.addressType) {
            case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: how = "a bad read"; break;
            case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: how = "a bad write"; break;
            case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: how = "a bad instruction fetch"; break;
            case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: how = "an instruction"; break;
            case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: how = "a bad instruction"; break;
            case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: how = "the instruction at fault"; break;
            default: break;
        }
        std::snprintf(buf, sizeof buf, "; %s at 0x%llx (within %llu bytes)", how,
                      static_cast<unsigned long long>(a.reportedAddress),
                      static_cast<unsigned long long>(a.addressPrecision));
        out += buf;
        if (trackAddresses()) out += whoseAddress(a.reportedAddress);
    }
    for (uint32_t i = 0; i < counts.vendorInfoCount; ++i) {
        std::snprintf(buf, sizeof buf, " (code 0x%llx, data 0x%llx)",
                      static_cast<unsigned long long>(vendor[i].vendorFaultCode),
                      static_cast<unsigned long long>(vendor[i].vendorFaultData));
        out += std::string("; ") + vendor[i].description + buf;
    }
    return out;
}

VkResult createDebugUtilsMessenger(VkInstance instance,
                                   const VkDebugUtilsMessengerCreateInfoEXT* pCreateInfo,
                                   const VkAllocationCallbacks* pAllocator,
                                   VkDebugUtilsMessengerEXT* pDebugMessenger)
{
    auto func = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    if (trackAddresses()) {
        const auto begin = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(instance, "vkCmdBeginDebugUtilsLabelEXT"));
        const auto end = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(instance, "vkCmdEndDebugUtilsLabelEXT"));
        if (begin && end) {
            gBeginLabel = begin;
            gEndLabel = end;
        }
    }
    if (func != nullptr) {
        return func(instance, pCreateInfo, pAllocator, pDebugMessenger);
    }
    return VK_ERROR_EXTENSION_NOT_PRESENT;
}

void destroyDebugUtilsMessenger(VkInstance instance,
                                VkDebugUtilsMessengerEXT debugMessenger,
                                const VkAllocationCallbacks* pAllocator)
{
    if (instance == VK_NULL_HANDLE || debugMessenger == VK_NULL_HANDLE) return;

    auto func = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    if (func != nullptr) {
        func(instance, debugMessenger, pAllocator);
    }
}

} // namespace bro::render
