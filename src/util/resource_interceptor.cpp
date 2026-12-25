#include "util/resource_interceptor.h"

#include "util/string_utils.h"

#include <atomic>

namespace bro::util {

namespace {
struct Slot {
    std::atomic<ResourceInterceptor> interceptor{nullptr};
    std::atomic<uint64_t> generation{0};

    void set(ResourceInterceptor fn, uint64_t number) {
        generation.store(number, std::memory_order_release);
        interceptor.store(fn, std::memory_order_release);
    }
    std::string tag(const char* name) const {
        if (!interceptor.load(std::memory_order_acquire)) return {};
        return name + std::to_string(generation.load(std::memory_order_acquire));
    }
};
Slot g_worker, g_tool;
}  // namespace

void setResourceInterceptor(ResourceInterceptor interceptor, uint64_t generation) { g_worker.set(interceptor, generation); }
void setToolInterceptor(ResourceInterceptor interceptor, uint64_t generation) { g_tool.set(interceptor, generation); }

bool resourceInterceptorInstalled() {
    return g_worker.interceptor.load(std::memory_order_acquire) || g_tool.interceptor.load(std::memory_order_acquire);
}

std::string interceptorTag() { return g_worker.tag("|sw") + g_tool.tag("|tool"); }

std::optional<InterceptedResource> interceptResource(const std::string& pathOrUrl, ResourceKind kind) {
    for (const Slot* slot : {&g_tool, &g_worker}) {
        const ResourceInterceptor interceptor = slot->interceptor.load(std::memory_order_acquire);
        if (!interceptor) continue;
        if (auto answer = interceptor(pathOrUrl, kind)) return answer;
    }
    return std::nullopt;
}

ResourceKind textResourceKind(const std::string& pathOrUrl) {
    const std::string name = toLower(pathOrUrl.substr(0, pathOrUrl.find_first_of("?#")));
    if (endsWith(name, ".html") || endsWith(name, ".htm")) return ResourceKind::Document;
    if (endsWith(name, ".css")) return ResourceKind::Style;
    return ResourceKind::Script;
}

}  // namespace bro::util
