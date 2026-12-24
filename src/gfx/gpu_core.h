#pragma once

// What a Gpu owns on the device (gpu.cpp, gpu_textures.cpp).

#include "gfx/gpu_frame.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <unordered_set>

namespace bro::gfx {

constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;   // of the push constants and the data

struct GpuCore : std::enable_shared_from_this<GpuCore> {
    using Clock = std::chrono::steady_clock;

    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        uint64_t alloc = 0;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };
    /// What one submission is recorded with; used again once it is done.
    struct Slot {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        Buffer data;         // read by the shaders
        Buffer staging;      // where the CPU cannot write `data` itself
        std::vector<VkDescriptorPool> sets;
        std::vector<VkImageView> views;   // of single levels, gone when it is used again
        uint32_t setsLeft = 0;
        size_t setPool = 0;
        uint64_t ticket = 0;
    };
    struct Retired {
        VkImage image;
        VkImageView view;
        uint64_t imageAlloc;
        VkBuffer buffer;
        uint64_t bufferAlloc;
        uint64_t ticket;
    };
    struct Picture {
        std::shared_ptr<Texture> texture;   // null: being made, or it could not be
        bool making = false;
        Clock::time_point used;
    };
    struct Spare {
        std::shared_ptr<Texture> texture;   // in use while anyone else holds it
        Clock::time_point used;
    };
    struct Upload {
        std::shared_ptr<Texture> texture;
        Buffer from;
    };

    explicit GpuCore(render::VulkanContext& v) : vulkan(&v) {}

    bool init();
    void shutdown();

    // Under `mutex`.
    void collect();
    std::shared_ptr<Texture> make(int width, int height, VkFormat format, uint32_t levels, VkImageUsageFlags usage);
    TextureRef takeSpare(VkFormat format, int width, int height);
    void retire(VkImage image, VkImageView view, uint64_t imageAlloc, const Buffer& buffer);
    std::unique_ptr<Slot> slot();
    uint64_t flushUploads();
    void smaller(Slot& s, const Texture& t);
    VkPipeline pipeline(GpuStage stage, GpuMix mix, VkFormat format);

    // Without it.
    TextureRef textureOf(const Image& image, bool mipmaps);
    uint64_t submit(std::unique_ptr<Slot> s);
    void record(Slot& s, const GpuFrame& frame);
    bool fill(Slot& s, const GpuFrame& frame, VkDeviceSize& wordsAt);
    VkDescriptorSet set(Slot& s, VkDescriptorSetLayout layout);
    VkDescriptorSet images(Slot& s, VkImageView first, VkImageView second);
    bool buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory);

    render::VulkanContext* vulkan;
    std::recursive_mutex mutex;   // a texture may go, and take it, under it
    std::condition_variable_any made;
    std::unordered_set<Texture*> live;
    std::vector<Retired> retired;
    std::vector<std::unique_ptr<Slot>> slots;
    std::vector<Spare> spares;
    std::unordered_map<uint64_t, Picture> pictures;   // by the image's id, with levels: its top bit set
    std::vector<Upload> uploads;                      // to be recorded before the next submission
    std::map<std::tuple<GpuStage, GpuMix, VkFormat>, VkPipeline> pipelines;
    VkShaderModule stages[6] = {};                    // vertex, then as GpuStage, then Smaller's own vertex
    std::string entries[6];
    VkDescriptorSetLayout dataLayout = VK_NULL_HANDLE, imageLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::shared_ptr<Texture> none;                    // bound where a draw reads no image
    bool writesData = false;                          // the CPU can write the GPU's own memory
    size_t bufferBytes = 0;
    Clock::time_point swept{};
};

} // namespace bro::gfx
