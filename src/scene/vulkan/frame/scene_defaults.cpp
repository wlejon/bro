#include "scene/vulkan/frame/scene_defaults.h"

#include "scene/vulkan/draw/scene_vk_custom_shader.h"

#include "util/log.h"

#include <cstring>
#include <iterator>

namespace bro::scene::vk {

namespace {

bool makePixel(SceneVkAllocator& allocator, const uint8_t (&rgba)[4], SceneVkImage& out) {
    TextureDesc desc{};
    desc.width = 1;
    desc.height = 1;
    desc.format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.generateMipmaps = false;
    desc.enableAnisotropy = false;
    return allocator.createTexture2D(rgba, desc, out);
}

VkSampler makeSampler(SceneVkDevice& device, float maxLod, VkFilter filter = VK_FILTER_LINEAR,
                      VkSamplerAddressMode address = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                      VkSamplerAddressMode addressT = VK_SAMPLER_ADDRESS_MODE_MAX_ENUM, float anisotropy = 1.0f) {
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = filter;
    info.minFilter = filter;
    info.mipmapMode = filter == VK_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = address;
    info.addressModeV = addressT == VK_SAMPLER_ADDRESS_MODE_MAX_ENUM ? address : addressT;
    info.addressModeW = address;
    info.anisotropyEnable = anisotropy > 1.0f ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = anisotropy;
    info.maxLod = maxLod;
    return device.sampler(info);
}

}  // namespace

bool SceneDefaults::setup(SceneVkDevice& device, SceneVkAllocator& allocator) {
    VkDevice dev = device.device();
    constexpr VkShaderStageFlags kVsFs = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    sampler = makeSampler(device, 0.0f);
    cubeSampler = makeSampler(device, 16.0f);
    nearestSampler = makeSampler(device, 0.0f, VK_FILTER_NEAREST);
    repeatSampler = makeSampler(device, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    mipSampler = makeSampler(device, VK_LOD_CLAMP_NONE);
    repeatSSampler = makeSampler(device, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                 VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    // For a surface's scan or a leaf's card, seen at any slant.
    constexpr float kSurfaceAnisotropy = 8.0f;
    const VkSampler surfaceSamplers[] = {
        makeSampler(device, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                    VK_SAMPLER_ADDRESS_MODE_MAX_ENUM, kSurfaceAnisotropy),
        makeSampler(device, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                    VK_SAMPLER_ADDRESS_MODE_MAX_ENUM, kSurfaceAnisotropy)};
    if (!surfaceSamplers[0] || !surfaceSamplers[1] || !sampler || !cubeSampler || !nearestSampler || !repeatSampler || !mipSampler || !repeatSSampler) {
        LOG_ERROR("SceneDefaults: Failed creating the default samplers");
        return false;
    }

    cameraLayout = SceneVkDescriptorLayoutBuilder::createCameraLayout(dev);
    lightingLayout = SceneVkDescriptorLayoutBuilder::createLightingLayout(dev, device.shadowCompareSampler(), cubeSampler);
    SceneVkDescriptorLayoutBuilder material;
    for (uint32_t i = 0; i < 5; ++i)
        material.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    // A volume's readings for the exposure meter (volume.bk, PassVolume).
    material.addBinding(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    materialLayout = material.build(dev);

    SceneVkDescriptorLayoutBuilder bone;
    bone.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kVsFs);
    // A procedural draw's segment records.
    bone.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kVsFs);
    // An instanced draw's copies, rows and their indices, and its rows of the
    // last render (draw/mesh.bk's instance_here, instance_then).
    bone.addBinding(2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    for (uint32_t i = 3; i <= 5; ++i) bone.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    boneLayout = bone.build(dev);

    constexpr VkShaderStageFlags kVsFsCs = kVsFs | VK_SHADER_STAGE_COMPUTE_BIT;
    SceneVkDescriptorLayoutBuilder custom;
    custom.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kVsFsCs);
    for (uint32_t i = 1; i <= kCustomImages; ++i)
        custom.addBinding(i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, kVsFsCs);
    // A brokernel hook's (custom.bk): the four immutable samplers, one per
    // binding (10..13), then its storage buffers (14..23).
    using CS = CustomShaderInterface;
    static_assert(CS::kLinear == 0 && CS::kRepeat == 1 && CS::kRepeatS == 2 && CS::kNearest == 3 &&
                  CS::kSamplerModes == 4 && CS::kKernelSamplersBinding == 10);
    const VkSampler kernelSamplers[CS::kSamplerModes] = {mipSampler, repeatSampler, repeatSSampler, nearestSampler};
    for (uint32_t i = 0; i < CS::kSamplerModes; ++i)
        custom.addSamplers(CS::kKernelSamplersBinding + i, {kernelSamplers[i]}, kVsFsCs);
    for (uint32_t i = 0; i < CS::kMaxBuffers; ++i)
        custom.addBinding(CS::kBuffersBinding + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kVsFsCs);
    static_assert(std::size(surfaceSamplers) == CS::kSurfaceSamplers);
    for (uint32_t i = 0; i < CS::kSurfaceSamplers; ++i)
        custom.addSamplers(CS::kSurfaceSamplersBinding + i, {surfaceSamplers[i]}, kVsFsCs);
    customLayout = custom.build(dev);

    SceneVkDescriptorLayoutBuilder empty;
    emptyLayout = empty.build(dev);

    if (!cameraLayout || !lightingLayout || !materialLayout || !boneLayout || !customLayout || !emptyLayout) {
        LOG_ERROR("SceneDefaults: Failed creating the shared set layouts");
        return false;
    }

    if (!makePixel(allocator, {255, 255, 255, 255}, white) ||
        !makePixel(allocator, {128, 128, 255, 255}, flatNormal) ||
        !makePixel(allocator, {0, 0, 0, 255}, black)) {
        LOG_ERROR("SceneDefaults: Failed creating the fallback textures");
        return false;
    }
    if (!allocator.createImage(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cube, 1, VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, 6, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)) {
        LOG_ERROR("SceneDefaults: Failed creating the fallback cube map");
        return false;
    }
    if (!allocator.createImage(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, zeroArray, 1, VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, VK_IMAGE_VIEW_TYPE_2D_ARRAY)) {
        LOG_ERROR("SceneDefaults: Failed creating the fallback 2D array");
        return false;
    }
    if (!allocator.createImage(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, zeroVolume, 1, VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, VK_IMAGE_VIEW_TYPE_3D, 1)) {
        LOG_ERROR("SceneDefaults: Failed creating the fallback 3D image");
        return false;
    }
    if (!allocator.createImage(1, 1, VK_FORMAT_R32_UINT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, zeroUintArray, 1, VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, VK_IMAGE_VIEW_TYPE_2D_ARRAY)) {
        LOG_ERROR("SceneDefaults: Failed creating the fallback uint 2D array");
        return false;
    }
    if (!allocator.createBuffer(1024, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                dummyStorage) ||
        !dummyStorage.mappedData) {
        LOG_ERROR("SceneDefaults: Failed creating the fallback storage buffer");
        return false;
    }
    std::memset(dummyStorage.mappedData, 0, 1024);

    if (!pool_.init(dev, 2)) return false;
    defaultMaterialSet = pool_.allocate(materialLayout);
    if (!defaultMaterialSet) return false;
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, white.view, sampler);
    writer.writeImage(1, flatNormal.view, sampler);
    writer.writeImage(2, white.view, sampler);
    writer.writeImage(3, black.view, sampler);
    writer.writeImage(4, white.view, sampler);
    writer.updateSet(dev, defaultMaterialSet);

    stillSet = pool_.allocate(boneLayout);
    if (!stillSet) return false;
    SceneVkDescriptorWriter still;
    still.writeBuffer(1, dummyStorage.buffer, 1024, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    still.writeBuffer(5, dummyStorage.buffer, 1024, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    still.updateSet(dev, stillSet);
    return true;
}

void SceneDefaults::cleanup(SceneVkDevice& device, SceneVkAllocator& allocator) {
    VkDevice dev = device.device();
    pool_.destroy();
    defaultMaterialSet = stillSet = VK_NULL_HANDLE;
    allocator.destroyImage(white);
    allocator.destroyImage(flatNormal);
    allocator.destroyImage(black);
    allocator.destroyImage(cube);
    allocator.destroyImage(zeroArray);
    allocator.destroyImage(zeroVolume);
    allocator.destroyImage(zeroUintArray);
    allocator.destroyBuffer(dummyStorage);
    // The samplers are the device's (VulkanContext::sampler).
    for (VkSampler* s : {&sampler, &cubeSampler, &nearestSampler, &repeatSampler, &mipSampler, &repeatSSampler}) {
        *s = VK_NULL_HANDLE;
    }
    for (VkDescriptorSetLayout* l : {&cameraLayout, &lightingLayout, &materialLayout, &boneLayout,
                                     &customLayout, &emptyLayout}) {
        if (*l != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(dev, *l, nullptr);
        *l = VK_NULL_HANDLE;
    }
}

}  // namespace bro::scene::vk
