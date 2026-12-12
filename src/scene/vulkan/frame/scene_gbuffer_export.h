#pragma once
// GPU compute pass that unpacks the last rendered frame's HDR, LDR, depth, and
// G-buffer targets directly into ComputeBuffers (zero-copy bro.tensor views).

#include "scene/gbuffer_export_types.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <vulkan/vulkan.h>
#include <string>

namespace bro::scene::vk {

struct SceneDefaults;
struct SceneGpu;
class SceneTargets;
struct InspectCamera;

class SceneGBufferExport {
public:
    bool setup(SceneGpu& gpu);
    void cleanup(SceneGpu& gpu);

    bool exportFrame(SceneGpu& gpu,
                     const SceneDefaults& defaults,
                     SceneTargets& targets,
                     const InspectCamera& cam,
                     const GBufferExportOutputs& outs,
                     int& outW,
                     int& outH,
                     std::string* err = nullptr);

private:
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    SceneVkBuffer dummyBuffer_;
};

}  // namespace bro::scene::vk
