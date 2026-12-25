#include "util/resource_interceptor.h"

#include "util/string_utils.h"

#include <atomic>

namespace bro::util {

namespace {
std::atomic<ResourceInterceptor> g_interceptor{nullptr};
std::atomic<uint64_t> g_generation{0};
}  // namespace

void setResourceInterceptor(ResourceInterceptor interceptor, uint64_t generation) {
    g_generation.store(generation, std::memory_order_release);
    g_interceptor.store(interceptor, std::memory_order_release);
}

bool resourceInterceptorInstalled() { return g_interceptor.load(std::memory_order_acquire) != nullptr; }

std::string interceptorTag() {
    if (!resourceInterceptorInstalled()) return {};
    return "|sw" + std::to_string(g_generation.load(std::memory_order_acquire));
}

std::optional<InterceptedResource> interceptResource(const std::string& pathOrUrl, ResourceKind kind) {
    const ResourceInterceptor interceptor = g_interceptor.load(std::memory_order_acquire);
    if (!interceptor) return std::nullopt;
    return interceptor(pathOrUrl, kind);
}

ResourceKind textResourceKind(const std::string& pathOrUrl) {
    const std::string name = toLower(pathOrUrl.substr(0, pathOrUrl.find_first_of("?#")));
    if (endsWith(name, ".html") || endsWith(name, ".htm")) return ResourceKind::Document;
    if (endsWith(name, ".css")) return ResourceKind::Style;
    return ResourceKind::Script;
}

}  // namespace bro::util
