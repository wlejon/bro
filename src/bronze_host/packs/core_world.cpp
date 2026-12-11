// Core 3D world, mesh, rigging, and game-AI navmesh installers (always in bro_bronze_host).

#include "bronze_host/host_extensions.h"

#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/native_scene_internal.h"
#include "dynamics/world.h"
#include "engine/engine.h"
#include "engine/navmesh_subsystem.h"

#include "api/api.h"  // brokit::api::resolveAssetPath
#include <brogameagent/api.h>
#include <brogameagent/types.h>
#include <bromesh/api.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

dynamics::World* bakeWorld(bronze::Value rootVal, uint32_t& mask) {
    bronze::embed::Persistent root(rootVal);
    dynamics::World* world = dynamicsWorld(dynamicsWorldId(bronze::embed::getProperty(root.get(), "fromDynamics")));
    mask = 0xffffffffu;
    bronze::Value mv = bronze::embed::getProperty(root.get(), "dynamicsMask");
    if (bronze::embed::isNumber(mv)) mask = static_cast<uint32_t>(static_cast<int64_t>(bronze::embed::toDouble(mv)));
    return world;
}

bool collectNavGeometry(bronze::Value rootValIn, std::vector<float>& xyz,
                        std::vector<uint32_t>& indices, std::string& err) {
    bronze::embed::Persistent rootVal(rootValIn);
    {
        uint32_t mask = 0;
        if (dynamics::World* world = bakeWorld(rootVal.get(), mask)) world->fixedTriangles(mask, xyz, indices);
    }

    bronze::Value fromTerrainV = bronze::embed::getProperty(rootVal.get(), "fromTerrain");
    if (bronze::embed::isUndefined(fromTerrainV) || bronze::embed::isNull(fromTerrainV)) return true;
    HostTerrainCell* tc = bronze::embed::isObject(fromTerrainV) ? terrainCellOf(fromTerrainV) : nullptr;
    if (!tc) {
        err = "bakeNavMesh: fromTerrain must be a scene.createTerrain() object";
        return false;
    }
    bronze::Value boundsV = bronze::embed::getProperty(rootVal.get(), "terrainBounds");
    if (!bronze::embed::isObject(boundsV)) {
        err = "bakeNavMesh: fromTerrain requires terrainBounds: {minX, minZ, maxX, maxZ}";
        return false;
    }
    bronze::embed::Persistent boundsRoot(boundsV);
    auto readBound = [&](const char* key, float& out) -> bool {
        bronze::Value v = bronze::embed::getProperty(boundsRoot.get(), key);
        if (!bronze::embed::isNumber(v)) return false;
        const double d = bronze::embed::toDouble(v);
        if (!std::isfinite(d)) return false;
        out = static_cast<float>(d);
        return true;
    };
    float minX = 0.0f, minZ = 0.0f, maxX = 0.0f, maxZ = 0.0f;
    if (!readBound("minX", minX) || !readBound("minZ", minZ) ||
        !readBound("maxX", maxX) || !readBound("maxZ", maxZ)) {
        err = "bakeNavMesh: terrainBounds requires finite minX, minZ, maxX, maxZ";
        return false;
    }
    auto readRootFloat = [&](const char* key, float def) -> float {
        bronze::Value v = bronze::embed::getProperty(rootVal.get(), key);
        if (!bronze::embed::isNumber(v)) return def;
        const double d = bronze::embed::toDouble(v);
        return std::isfinite(d) ? static_cast<float>(d) : def;
    };
    float step = readRootFloat("terrainStep", 1.0f);
    if (step <= 0.0f) step = 1.0f;
    float rayStart = readRootFloat("terrainRayStart", 100.0f);
    float rayLength = readRootFloat("terrainRayLength", 200.0f);

    if (maxX < minX || maxZ < minZ) return true;
    const double rawNx = std::floor(static_cast<double>(maxX - minX) / step) + 1.0;
    const double rawNz = std::floor(static_cast<double>(maxZ - minZ) / step) + 1.0;
    if (!(rawNx >= 2.0 && rawNz >= 2.0 && rawNx <= 4096.0 && rawNz <= 4096.0 && rawNx * rawNz <= 4194304.0)) {
        err = "bakeNavMesh: terrain grid dimensions out of range";
        return false;
    }
    const int nx = static_cast<int>(rawNx);
    const int nz = static_cast<int>(rawNz);
    if (nx >= 2 && nz >= 2) {
        uint32_t baseIdx = static_cast<uint32_t>(xyz.size() / 3);
        for (int ix = 0; ix < nx; ++ix) {
            float x = minX + ix * step;
            for (int iz = 0; iz < nz; ++iz) {
                float z = minZ + iz * step;
                float y = 0.0f;
                terrainSampleHeight(tc, x, z, rayStart, rayLength, y);
                xyz.push_back(x);
                xyz.push_back(y);
                xyz.push_back(z);
            }
        }
        for (int ix = 0; ix < nx - 1; ++ix) {
            for (int iz = 0; iz < nz - 1; ++iz) {
                uint32_t v00 = baseIdx + ix * nz + iz;
                uint32_t v01 = baseIdx + ix * nz + (iz + 1);
                uint32_t v10 = baseIdx + (ix + 1) * nz + iz;
                uint32_t v11 = baseIdx + (ix + 1) * nz + (iz + 1);
                indices.push_back(v00);
                indices.push_back(v01);
                indices.push_back(v10);
                indices.push_back(v10);
                indices.push_back(v01);
                indices.push_back(v11);
            }
        }
    }
    return true;
}

bool collectNavObstacles(bronze::Value rootValIn, float minX, float maxX, float minZ, float maxZ,
                         std::vector<brogameagent::AABB>& outBoxes, std::string&) {
    bronze::embed::Persistent rootVal(rootValIn);
    {
        uint32_t mask = 0;
        if (dynamics::World* dyn = bakeWorld(rootVal.get(), mask)) {
            float lo = -1e9f, hi = 1e9f;
            bronze::Value v = bronze::embed::getProperty(rootVal.get(), "dynamicsMinY");
            if (bronze::embed::isNumber(v)) lo = static_cast<float>(bronze::embed::toDouble(v));
            v = bronze::embed::getProperty(rootVal.get(), "dynamicsMaxY");
            if (bronze::embed::isNumber(v)) hi = static_cast<float>(bronze::embed::toDouble(v));
            for (const dynamics::Bounds& b : dyn->fixedBounds(mask)) {
                if (b.max[1] < lo || b.min[1] > hi) continue;
                if (b.min[0] <= minX && b.max[0] >= maxX && b.min[2] <= minZ && b.max[2] >= maxZ) continue;
                outBoxes.push_back(brogameagent::AABB{0.5f * (b.min[0] + b.max[0]), 0.5f * (b.min[2] + b.max[2]),
                                                      0.5f * (b.max[0] - b.min[0]), 0.5f * (b.max[2] - b.min[2])});
            }
        }
    }
    return true;
}

void installGameAiHooks() {
    brogameagent::api::NavMeshHooks hooks;
    hooks.registerNavMeshForPump = [](const std::shared_ptr<brogameagent::NavMesh>& m) {
        bro::engine::registerNavMeshForPump(m);
    };
    hooks.collectGeometry = &collectNavGeometry;
    hooks.collectObstacles = &collectNavObstacles;
    brogameagent::api::setNavMeshHooks(hooks);
}

}  // namespace

void installGameAiJsApi() {
    ensureTensorApi();
    brogameagent::api::installGameAi();
}

void installMeshJsApi() {
    bromesh::api::installMesh();
    bromesh::api::installRigging();
    installSdfGraphGpuExtensions();
}

void installCoreWorldApis(engine::Engine& /*engine*/, bool /*installHooks*/) {
    installGameAiHooks();
    setPathResolverOnce<&bromesh::api::setPathResolver, &brokit::api::resolveAssetPath>();
}

void installWorkerCoreWorldApis() {
    brogameagent::api::installGameAi();
    setPathResolverOnce<&bromesh::api::setPathResolver, &brokit::api::resolveAssetPath>();
    bromesh::api::installMesh();
    bromesh::api::installRigging();
}

void shutdownCoreWorldForReload() {}

}  // namespace bro::bronze_host
