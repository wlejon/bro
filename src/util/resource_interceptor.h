#pragma once

// The page's own loads (a <script>, a stylesheet, an <img> or a CSS url(), a
// font, a <video>), offered to a service worker before they are read from
// disk or fetched (bronze_host/host_service_worker.h). The bronze host
// installs the function while a service worker with a fetch handler controls
// the page; with none installed a load pays one atomic read.

#include <cstdint>
#include <optional>
#include <string>

namespace bro::util {

enum class ResourceKind { Document, Script, Style, Image, Font, Media };

struct InterceptedResource {
    bool failed = false;  // the worker answered with an error: the load fails
    std::string bytes;
    std::string contentType;
};

/// Nothing: read or fetch it as ever. Waits for the worker's answer, so a
/// loader calls it where it would read the file.
using ResourceInterceptor = std::optional<InterceptedResource> (*)(const std::string& pathOrUrl, ResourceKind kind);

/// `generation` names whose answers these are, so that a store keyed by what
/// was loaded does not take one worker's answer for another's (interceptorTag).
void setResourceInterceptor(ResourceInterceptor interceptor, uint64_t generation = 0);
/// The same for a developer's tool (cdp/cdp_intercept.cpp), asked first.
void setToolInterceptor(ResourceInterceptor interceptor, uint64_t generation);
bool resourceInterceptorInstalled();
/// "" with none installed.
std::string interceptorTag();

std::optional<InterceptedResource> interceptResource(const std::string& pathOrUrl, ResourceKind kind);

/// The kind AppLoader's text loads are, by the name's extension.
ResourceKind textResourceKind(const std::string& pathOrUrl);

}  // namespace bro::util
