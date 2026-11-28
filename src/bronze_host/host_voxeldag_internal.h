#pragma once

#include "bronze_host/host_voxeldag.h"
#include "embed/embed_host_class.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_graph.h"

#include <brokernel/api.h>
#include <bromesh/voxel/voxel_dag.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host::voxeldag_detail {

struct WorldHandle {
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    uint32_t nodeId = 0;

    std::shared_ptr<brokernel::api::GpuBuffer> gpuRegions;
    std::shared_ptr<brokernel::api::GpuBuffer> gpuNodes;
    std::shared_ptr<brokernel::api::GpuBuffer> gpuChildren;
    std::shared_ptr<brokernel::api::GpuBuffer> gpuBricks;
    std::shared_ptr<brokernel::api::GpuBuffer> gpuAttrs;
    std::shared_ptr<brokernel::api::GpuBuffer> gpuAnimClips;
    std::shared_ptr<brokernel::api::GpuBuffer> gpuAnimFrames;
    uint64_t syncedPoolGen = 0;
    uint64_t syncedRegionsGen = 0;
    uint32_t regionCount = 0;
    double syncedAnchor[3] = {0.0, 0.0, 0.0};
};

extern bronze::embed::HostClass g_worldClass;

double numberOr(bronze::Value obj, const char* key, double fallback);
int32_t intOr(bronze::Value obj, const char* key, int32_t fallback, int32_t lo, int32_t hi);
bool boolOr(bronze::Value obj, const char* key, bool fallback);
std::string stringOr(bronze::Value obj, const char* key, const char* fallback);
bool readFloatVec(bronze::Value valIn, std::vector<float>& out);
bool readU32Vec(bronze::Value valIn, std::vector<uint32_t>& out);
WorldHandle* worldOf(bronze::Value self, const char* what, scene::VoxelWorldNode** outNode = nullptr,
                     scene::SceneGraph** outGraph = nullptr);
bromesh::VoxelState parseStateOpt(bronze::Value opts, bromesh::VoxelState fallback);
bromesh::DagVoxelizeOptions parseVoxOpts(bronze::Value optsIn, int depthDefault, bromesh::VoxelState stateDefault);
bronze::Value makeArchetypeResult(scene::VoxelWorldNode* vw, uint32_t ref, bool isLeaf, int depth);
std::function<float(float, float, float)> buildAnalyticSdf(bronze::Value shapeValIn);

bronze::Value buildSdfArchetype(bronze::Value selfIn, std::span<const bronze::Value> args,
                                bromesh::VoxelState defaultState);
bronze::Value js_addArchetypeFromMesh(bronze::Value self, std::span<const bronze::Value> args);
bronze::Value js_addArchetypeFromMeshLater(bronze::Value selfIn, std::span<const bronze::Value> args);
bronze::Value js_addArchetypeFromVox(bronze::Value self, std::span<const bronze::Value> args);
bronze::Value js_addArchetypeFromBox(bronze::Value self, std::span<const bronze::Value> args);
void installVoxelDagJobClass();
void stopVoxelizeWorker();

}  // namespace bro::bronze_host::voxeldag_detail
