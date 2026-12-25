#pragma once

// What a Gpu owns on the device (gpu.cpp, gpu_textures.cpp).

#include "gfx/gpu_frame.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <thread>
#include <unordered_set>

namespace bro::render { class DevicePlanes; }

namespace bro::gfx {

constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;   // of the push constants and the data

constexpr uint64_t kWithLevels = uint64_t(1) << 63;   // in the key of a picture that has its smaller levels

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
        Clock::time_point used{};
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
        enum class State : uint8_t { Asked, Making, Done };   // Asked: whoever wants it first makes it
        std::shared_ptr<Texture> texture;   // null: not Done, or it could not be made
        State state = State::Done;
        Clock::time_point used;
        bool video = false;
        std::weak_ptr<const void> owner;    // of the pixels: with them gone, nobody will ask again
        bool owned = false;
    };
    struct Spare {
        std::shared_ptr<Texture> texture;   // in use while anyone else holds it
        Clock::time_point used;
    };
    struct Upload {
        std::shared_ptr<Texture> texture;
        Buffer from;
        int row = 0;                        // those before it are there already
        uint64_t copied = 0;                // by the upload queue, which has let go of it: its ticket
        std::shared_ptr<Texture> planes;    // a video's, from which `texture` is drawn
        util::YuvColour colour;             // what those mean
        std::shared_ptr<const render::DevicePlanes> device;   // or a video's that is here already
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
    /// Destroys a slot the GPU is done with (the mutex held).
    void destroy(Slot& s);
    uint64_t flushUploads();
    void smaller(Slot& s, const Texture& t);
    bool fromPlanes(Slot& s, const Upload& u);
    void over(Slot& s, VkPipeline p, VkImageView to, int width, int height, VkDescriptorSet from, const float (&push)[4]);
    VkPipeline pipeline(GpuStage stage, GpuMix mix, VkFormat format);

    // Without it.
    TextureRef textureOf(const Image& image, bool mipmaps);
    std::shared_ptr<Texture> makePicture(const Image& image, uint32_t levels, bool ahead);
    std::shared_ptr<Texture> makeHalves(const Image& image, uint32_t levels, bool ahead);
    bool readBack(const Texture& from, const IRect& r, void* out, size_t stride);
    bool copyAhead(Upload& u);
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
    VkShaderModule stages[7] = {};                    // vertex, then as GpuStage, then that of Smaller and Video
    std::string entries[7];
    VkDescriptorSetLayout dataLayout = VK_NULL_HANDLE, imageLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::shared_ptr<Texture> none;                    // bound where a draw reads no image
    bool writesData = false;                          // the CPU can write the GPU's own memory
    size_t bufferBytes = 0;
    Clock::time_point swept{};

    // Uploads ahead of the drawing (gpu_upload.cpp).
    void takeUploads();
    void stopUploads();
    void uploadLoop();
    PreloadRef preload(ImageRef image);
    Gpu::Memory memory();
    std::thread uploader;
    std::condition_variable_any asked;
    std::deque<std::shared_ptr<Preload>> preloads;   // under `mutex`, as is
    bool stop = false;
};

/// How many bytes a texel is.
size_t texelBytes(VkFormat format);

/// Rows of a picture whose buffer holds all of it, to its first level.
void copyRows(VkCommandBuffer cmd, VkBuffer from, const Texture& to, int row, int rows);

} // namespace bro::gfx
