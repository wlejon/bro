#pragma once

#include <cstdint>

namespace bro::scene {

/// World-space ray submitted to SceneRayWorld hardware ray-query batching.
struct RtRayQueryDesc {
    double origin[3] = {0.0, 0.0, 0.0};
    float dir[3] = {0.0f, 1.0f, 0.0f};
    float tmin = 1e-3f;
    float tmax = 100.0f;
};

/// Result returned by SceneRayWorld hardware ray-query batching.
struct RtRayQueryHit {
    bool hit = false;
    float distance = -1.0f;
    float point[3] = {0.0f, 0.0f, 0.0f};
    float normal[3] = {0.0f, 1.0f, 0.0f};
    uint32_t nodeId = 0;
    float transmission = 0.0f;
    float roughness = 0.8f;
    uint32_t flags = 0;
};

}  // namespace bro::scene
