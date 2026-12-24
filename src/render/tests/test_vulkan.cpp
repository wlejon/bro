// bro_vulkan_test: the shared GPU frame/submission core (VulkanQueue,
// VulkanFrames), the presenter's offscreen composite + readback,
// drawing on the shared device (gfx::Gpu), the render module's brokernel
// stages, the persisted pipeline cache, and — where a display is
// available — the swapchain following its window. Run with
// BRO_VK_VALIDATION=1 to also fail on any validation error.

#include "gfx/canvas.h"
#include "render/kernel_shader.h"
#include "render/surface.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "render/vulkan_presenter.h"
#include "render/vulkan_swapchain.h"
#include "render/vulkan_util.h"
#include "platform/window.h"
#include "platform/window_system.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace bro;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "  FAIL: " #cond " (line " << __LINE__ << ")" << std::endl;  \
            ++gFailures;                                                              \
        }                                                                             \
    } while (0)

bool near(int a, int b, int tol = 2) { return std::abs(a - b) <= tol; }

const uint8_t* px(const std::vector<uint8_t>& p, uint32_t w, uint32_t x, uint32_t y) {
    return p.data() + (static_cast<size_t>(y) * w + x) * 4;
}

void testQueueAndFrames(render::VulkanContext& ctx) {
    std::cout << "[queue/frames] tickets, immediate submits, arenas, deferred destruction" << std::endl;
    auto& queue = ctx.queue();
    auto& frames = ctx.frames();

    // An immediate submit waits for its own ticket: the fill is visible after.
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    uint64_t id = 0;
    void* mapped = nullptr;
    CHECK(ctx.createBuffer(256, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           buf, mem, off, id, mapped));
    const uint64_t before = queue.lastSubmittedTicket();
    CHECK(queue.submitImmediate([&](VkCommandBuffer cmd) { vkCmdFillBuffer(cmd, buf, 0, 256, 0xA5A5A5A5u); }));
    CHECK(queue.lastSubmittedTicket() == before + 1);
    CHECK(queue.completedTicket() >= before + 1);
    CHECK(mapped && static_cast<uint8_t*>(mapped)[255] == 0xA5);

    // Frame ring: upload slices are aligned, survive the frame, and the arena
    // grows past one chunk.
    frames.beginFrame();
    const uint64_t serial = frames.frameSerial();
    render::UploadSlice a = frames.allocUpload(100, 256);
    render::UploadSlice b = frames.allocUpload(12ull * 1024 * 1024);  // bigger than a chunk
    CHECK(a && b && a.offset % 256 == 0);
    std::memset(b.mapped, 0x5A, b.size);
    CHECK(static_cast<uint8_t*>(b.mapped)[b.size - 1] == 0x5A);

    // Descriptor arena: more sets than one pool holds.
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(ctx.device(), &li, nullptr, &layout);
    bool allSets = true;
    for (int i = 0; i < 600; ++i) allSets = allSets && frames.allocDescriptorSet(layout) != VK_NULL_HANDLE;
    CHECK(allSets);

    // A frame command buffer, and something it uses destroyed through defer().
    VkCommandBuffer cmd = frames.beginCommands();
    vkCmdFillBuffer(cmd, buf, 0, 256, 0x11111111u);
    const uint64_t t = frames.submit(cmd);
    CHECK(t > 0);
    int destroyed = 0;
    frames.defer([&] { ++destroyed; ctx.destroyBuffer(buf, id); });
    frames.beginFrame();  // frame `serial` closes; its slot is not reused yet
    CHECK(destroyed == 0);
    // (A frame that takes nothing of its slot stays open while the next slot
    // is on the GPU; this one takes an upload, so it closes.)
    CHECK(frames.allocUpload(16));
    frames.beginFrame();  // the slot comes round: its submissions are complete
    CHECK(destroyed == 1);
    CHECK(queue.isComplete(t));
    CHECK(frames.frameSerial() == serial + 2);
    vkDestroyDescriptorSetLayout(ctx.device(), layout, nullptr);
}

// Submissions from several threads at once: every ticket is handed out once,
// in order per thread; a ticket can be waited on (from any thread, or by a
// later batch) the moment submit() returns, before the queue's thread has
// submitted it; work submitted after a ticket runs after it; and a batch that
// waits on another queue's ticket is held until that queue submits it.
void testQueueThreads(render::VulkanContext& ctx) {
    std::cout << "[queue] multi-thread submission order and ticket waits" << std::endl;
    auto& queue = ctx.queue();
    VkDevice dev = ctx.device();
    const uint32_t family = static_cast<uint32_t>(ctx.queueFamilies().graphicsFamily);

    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    uint64_t id = 0;
    void* mapped = nullptr;
    constexpr int kThreads = 4;
    constexpr int kPerThread = 150;
    CHECK(ctx.createBuffer(4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           buf, mem, off, id, mapped));
    if (!mapped) return;
    std::memset(mapped, 0, 4096);

    std::vector<std::vector<uint64_t>> tickets(kThreads);
    std::vector<int> badWaits(kThreads, 0);
    std::vector<std::thread> threads;
    const uint64_t first = queue.lastSubmittedTicket();
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
            VkCommandPool pool = VK_NULL_HANDLE;
            vkCreateCommandPool(dev, &poolInfo, nullptr, &pool);
            std::vector<VkCommandBuffer> cmds(kPerThread);
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                           VK_COMMAND_BUFFER_LEVEL_PRIMARY, static_cast<uint32_t>(kPerThread)};
            vkAllocateCommandBuffers(dev, &ai, cmds.data());
            for (int i = 0; i < kPerThread; ++i) {
                VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                vkBeginCommandBuffer(cmds[i], &begin);
                // Each thread counts in its own word: synchronize prior fill writes
                // to the same slot (consecutive queue submits are not implicitly
                // memory-synchronized in Vulkan) before writing the next value.
                if (i > 0) {
                    VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
                    bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    bb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bb.buffer = buf;
                    bb.offset = static_cast<VkDeviceSize>(t) * 256;
                    bb.size = 4;
                    vkCmdPipelineBarrier(cmds[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                         0, 0, nullptr, 1, &bb, 0, nullptr);
                }
                const uint32_t value = static_cast<uint32_t>(i + 1);
                vkCmdFillBuffer(cmds[i], buf, static_cast<VkDeviceSize>(t) * 256, 4, value);
                vkEndCommandBuffer(cmds[i]);
                render::QueueSubmit batch;
                batch.commandBuffers.push_back(cmds[i]);
                // Every other batch also waits on this thread's previous ticket.
                if (i % 2 == 1)
                    batch.waits.push_back({queue.timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, tickets[t].back()});
                tickets[t].push_back(queue.submit(batch));
                // Waited on at once, every tenth: before the queue's thread
                // may have submitted it.
                if (i % 10 == 0 && !queue.wait(tickets[t].back())) ++badWaits[t];
            }
            if (!queue.wait(tickets[t].back())) ++badWaits[t];
            vkDestroyCommandPool(dev, pool, nullptr);
        });
    }
    for (auto& th : threads) th.join();

    std::vector<uint64_t> all;
    for (int t = 0; t < kThreads; ++t) {
        CHECK(badWaits[t] == 0);
        CHECK(static_cast<int>(tickets[t].size()) == kPerThread);
        bool increasing = true;
        for (size_t i = 1; i < tickets[t].size(); ++i) increasing = increasing && tickets[t][i] > tickets[t][i - 1];
        CHECK(increasing);
        all.insert(all.end(), tickets[t].begin(), tickets[t].end());
        // The last fill of each thread is what its word holds.
        CHECK(static_cast<uint32_t*>(mapped)[t * 64] == static_cast<uint32_t>(kPerThread));
    }
    std::sort(all.begin(), all.end());
    bool contiguous = all.size() == static_cast<size_t>(kThreads * kPerThread) && all.front() == first + 1;
    for (size_t i = 1; contiguous && i < all.size(); ++i) contiguous = all[i] == all[i - 1] + 1;
    CHECK(contiguous);
    CHECK(queue.completedTicket() >= all.back());

    // Across queues: a graphics batch waiting on an upload-queue ticket the
    // moment it is handed out completes only after it.
    if (render::VulkanQueue* upload = ctx.uploadQueue()) {
        for (int i = 0; i < 50; ++i) {
            const uint64_t upTicket = upload->submit(render::QueueSubmit{});
            CHECK(upTicket > 0);
            const uint64_t gTicket = queue.submit(
                render::QueueSubmit{{}, {{upload->timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, upTicket}}, {}});
            CHECK(gTicket > 0 && queue.wait(gTicket));
            CHECK(upload->isComplete(upTicket));
        }
    } else {
        std::cout << "  (no upload queue: the cross-queue case is skipped)" << std::endl;
    }
    ctx.destroyBuffer(buf, id);
}

// An RGBA8 image cleared to `color` and left in SHADER_READ_ONLY_OPTIMAL.
struct TestImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    uint64_t id = 0;
};
TestImage makeClearedImage(render::VulkanContext& ctx, uint32_t w, uint32_t h, VkClearColorValue color) {
    TestImage t;
    ctx.createImage(w, h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, t.image, t.mem, t.off, t.id);
    ctx.queue().submitImmediate([&](VkCommandBuffer cmd) {
        const VkImageSubresourceRange range = render::colorRange();
        render::cmdTransitionImage(cmd, t.image, range, VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdClearColorImage(cmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
        render::cmdTransitionImage(cmd, t.image, range, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    return t;
}

// RGBA pixels: `all` everywhere, `corner` in the first n x n.
std::vector<uint8_t> pixelsOf(std::array<uint8_t, 4> all, std::array<uint8_t, 4> corner = {}, int n = 0) {
    std::vector<uint8_t> out;
    for (int i = 0; i < 64 * 64; ++i) {
        const auto& c = i % 64 < n && i / 64 < n ? corner : all;
        out.insert(out.end(), c.begin(), c.end());
    }
    return out;
}
render::PresentPixels layerOf(const std::vector<uint8_t>& p) {
    render::PresentPixels l;
    l.pixels = p.data(), l.width = l.height = 64, l.stride = 64 * 4;
    return l;
}

void testPresenterOffscreen(render::VulkanContext& ctx) {
    std::cout << "[presenter] offscreen composite + readback" << std::endl;
    render::VulkanPresenter presenter(ctx);
    CHECK(presenter.init());
    std::vector<uint8_t> out;
    uint32_t w = 0, h = 0;
    CHECK(!presenter.readbackPixels(out, w, h));  // nothing presented yet

    // CPU pixels only, BGRA: red with a green top-left quarter.
    ctx.frames().beginFrame();
    const auto quartered = pixelsOf({0, 0, 255, 255}, {0, 255, 0, 255}, 32);
    CHECK(presenter.presentPixels(quartered.data(), 64, 64, 64 * 4, true));
    CHECK(presenter.readbackPixels(out, w, h));
    CHECK(w == 64 && h == 64);
    if (w == 64 && h == 64) {
        const uint8_t* tl = px(out, w, 0, 0);
        const uint8_t* br = px(out, w, 63, 63);
        CHECK(tl[0] == 0 && tl[1] == 255 && tl[2] == 0 && tl[3] == 255);
        CHECK(br[0] == 255 && br[1] == 0 && br[2] == 0 && br[3] == 255);
    }

    // A GPU image (blue, 48x48) under a larger UI layer above (64x64): a
    // half-transparent red premultiplied pixel blends; the rest of the layer
    // is transparent; outside the image is the clear color.
    TestImage blue = makeClearedImage(ctx, 48, 48, {{0.0f, 0.0f, 1.0f, 1.0f}});
    const auto above = pixelsOf({}, {128, 0, 0, 128}, 8);

    // Present twice in one frame: the second must not reuse (and overwrite)
    // the first's in-flight layer texture.
    ctx.frames().beginFrame();
    render::PresentFrame frame;
    frame.images.push_back(
        render::PresentImage::at1to1(blue.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 48, 48));
    frame.images[0].above = layerOf(above);
    frame.clearColor[0] = 0.0f; frame.clearColor[1] = 1.0f; frame.clearColor[2] = 0.0f; frame.clearColor[3] = 1.0f;
    CHECK(presenter.present(frame));
    CHECK(presenter.present(frame));
    CHECK(presenter.readbackPixels(out, w, h));
    CHECK(w == 64 && h == 64);
    if (w == 64 && h == 64) {
        const uint8_t* blended = px(out, w, 2, 2);  // 50% red over blue
        CHECK(near(blended[0], 128) && blended[1] == 0 && near(blended[2], 127) && blended[3] == 255);
        const uint8_t* image = px(out, w, 40, 40);  // blue image, transparent layer above
        CHECK(image[0] == 0 && image[1] == 0 && image[2] == 255);
        const uint8_t* clear = px(out, w, 60, 60);  // beyond the image: clear color
        CHECK(clear[0] == 0 && clear[1] == 255 && clear[2] == 0);
    }

    // All three layers: a half-transparent (premultiplied) image blends over
    // the opaque white layer below it, and the layer above over both.
    TestImage halfBlue = makeClearedImage(ctx, 48, 48, {{0.0f, 0.0f, 0.5f, 0.5f}});
    const auto below = pixelsOf({255, 255, 255, 255});
    ctx.frames().beginFrame();
    frame.images[0].image = halfBlue.image;
    frame.below = layerOf(below);
    CHECK(presenter.present(frame));
    CHECK(presenter.readbackPixels(out, w, h));
    if (w == 64 && h == 64) {
        const uint8_t* mid = px(out, w, 40, 40);  // half blue over white
        CHECK(near(mid[0], 128) && near(mid[1], 128) && mid[2] == 255 && mid[3] == 255);
        const uint8_t* top = px(out, w, 2, 2);    // half red over that
        CHECK(near(top[0], 191) && near(top[1], 64) && near(top[2], 128));
        const uint8_t* outside = px(out, w, 60, 60);  // only the layer below
        CHECK(outside[0] == 255 && outside[1] == 255 && outside[2] == 255);
    }

    // Images placed anywhere, scaled and clipped, several in one frame: the
    // blue image squeezed into a 16x16 square at (8,8) and cut to its left
    // half, then the half-blue one at (40,40), past the frame's edge.
    ctx.frames().beginFrame();
    render::PresentFrame placed;
    placed.below = layerOf(below);
    render::PresentImage& squeezed = placed.images.emplace_back(
        render::PresentImage::at1to1(blue.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 48, 48));
    squeezed.dstX = squeezed.dstY = 8.0f;
    squeezed.dstW = squeezed.dstH = 16.0f;
    squeezed.clipped = true;
    squeezed.clip = {{8, 8}, {8, 16}};
    render::PresentImage& offset = placed.images.emplace_back(
        render::PresentImage::at1to1(halfBlue.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 48, 48));
    offset.dstX = offset.dstY = 40.0f;
    CHECK(presenter.present(placed));
    CHECK(presenter.readbackPixels(out, w, h));
    CHECK(w == 64 && h == 64);
    if (w == 64 && h == 64) {
        const uint8_t* in = px(out, w, 10, 10);  // the squeezed image, inside its clip
        CHECK(in[0] == 0 && in[1] == 0 && in[2] == 255);
        const uint8_t* cut = px(out, w, 20, 10);  // inside its rectangle, outside the clip
        CHECK(cut[0] == 255 && cut[1] == 255 && cut[2] == 255);
        const uint8_t* corner = px(out, w, 4, 4);  // beside it
        CHECK(corner[0] == 255 && corner[1] == 255 && corner[2] == 255);
        const uint8_t* half = px(out, w, 50, 50);  // the second image, half blue over white
        CHECK(near(half[0], 128) && near(half[1], 128) && half[2] == 255);
        const uint8_t* before = px(out, w, 36, 50);  // left of it
        CHECK(before[0] == 255 && before[1] == 255 && before[2] == 255);
    }
    ctx.queue().waitIdle();
    ctx.destroyImage(halfBlue.image, halfBlue.id);
    ctx.queue().waitIdle();
    ctx.destroyImage(blue.image, blue.id);
}

// The render module's brokernel stages compile, once each.
void testKernelShaders() {
    std::cout << "[kernel] the render stages' brokernel -> SPIR-V" << std::endl;
    const std::pair<render::RenderKernelSource, const char*> stages[] = {
        {render::RenderKernelSource::Present, "present_quad_vert"},
        {render::RenderKernelSource::Present, "present_overlay_frag"},
        {render::RenderKernelSource::FrameDiff, "frame_diff_comp"},
        {render::RenderKernelSource::KernelCanvas, "blit_rgba8"},
        {render::RenderKernelSource::KernelCanvas, "blit_rgba32f"},
    };
    for (const auto& [source, entry] : stages) {
        std::string err;
        const render::KernelShader shader = render::renderKernelShader(source, entry, &err);
        if (!shader) std::cerr << entry << ": " << err << std::endl;
        CHECK(shader.spirv.size() > 5 && shader.spirv[0] == 0x07230203u);
        CHECK(!shader.entry.empty());
        // Kept: the same stage answers the same words.
        CHECK(render::renderKernelShader(source, entry).spirv == shader.spirv);
    }
    std::string err;
    CHECK(!render::renderKernelShader(render::RenderKernelSource::Present, "no_such_entry", &err));
    CHECK(!err.empty());
}

// A real window: the swapchain follows its size, minimizing presents nothing,
// and the vsync preference switches the present mode.
void testSwapchain() {
    platform::WindowConfig wcfg;
    wcfg.title = "bro_vulkan_test";
    wcfg.width = 160;
    wcfg.height = 120;
    wcfg.fitToWorkArea = true;
    std::unique_ptr<platform::Window> windowPtr;
    try {
        windowPtr = platform::createWindow(wcfg);
    } catch (const std::exception& e) {
        std::cout << "[swapchain] SKIPPED (no window: " << e.what() << ")" << std::endl;
        return;
    }
    platform::Window& window = *windowPtr;
    const std::string driver = platform::windowSystem().driverName();
    if (driver.empty() || driver == "offscreen") {
        std::cout << "[swapchain] SKIPPED (no display)" << std::endl;
        return;
    }
    std::cout << "[swapchain] presentation on a " << driver << " window" << std::endl;
    render::VulkanContextConfig cfg;
    render::VulkanContext ctx(cfg);
    CHECK(ctx.init(&window));
    if (!ctx.isValid()) return;
    render::VulkanSwapchain swapchain(ctx, &window, /*vsync=*/true);
    CHECK(swapchain.init());
    render::VulkanPresenter presenter(ctx, swapchain);
    CHECK(presenter.init());

    auto presentFrame = [&](uint32_t w, uint32_t h) {
        ctx.frames().beginFrame();
        std::vector<uint32_t> pixels(static_cast<size_t>(w) * h, 0xFF336699u);
        return presenter.presentPixels(pixels.data(), w, h);
    };
    for (int i = 0; i < 4; ++i) CHECK(presentFrame(160, 120));
    // A window that paces its own frames (Wayland) takes MAILBOX where offered.
    CHECK(swapchain.presentMode() == VK_PRESENT_MODE_FIFO_KHR ||
          swapchain.presentMode() == VK_PRESENT_MODE_FIFO_RELAXED_KHR ||
          (window.pacesPresents() && swapchain.presentMode() == VK_PRESENT_MODE_MAILBOX_KHR));

    // Resize: the swapchain follows the window, whatever size the frame is.
    window.setWindowSize(220, 170);
    window.sync();
    for (int i = 0; i < 4; ++i) {
        platform::pumpEvents();
        CHECK(presentFrame(160, 120));
    }
    int pw = 0, ph = 0;
    window.getSizeInPixels(pw, ph);
    CHECK(swapchain.extent().width == static_cast<uint32_t>(pw));
    CHECK(swapchain.extent().height == static_cast<uint32_t>(ph));

    swapchain.setVSync(false);
    CHECK(presentFrame(160, 120));
    std::cout << "  vsync off -> present mode " << swapchain.presentMode() << std::endl;

    // Hidden: nothing to present, and nothing fails.
    window.hide();
    window.sync();
    CHECK(presentFrame(160, 120));
    window.show();
    window.sync();
    for (int i = 0; i < 3; ++i) CHECK(presentFrame(160, 120));
    ctx.queue().waitIdle();
}

void testDrawing(render::VulkanContext& ctx) {
    std::cout << "[drawing] on the shared device, textures sampled in place" << std::endl;
    const std::unique_ptr<gfx::Gpu> gpu = gfx::Gpu::make(ctx);
    CHECK(gpu != nullptr);
    if (!gpu) return;
    render::VulkanQueue& queue = ctx.queue();

    const gfx::TextureRef surf = gpu->target(64, 64);
    CHECK(surf && surf->view() != VK_NULL_HANDLE);
    if (!surf) return;
    const auto solid = [](float r, float g, float b, float a, gfx::Blend blend = gfx::Blend::SrcOver) {
        gfx::Paint p;
        p.color = {r, g, b, a};
        p.blend = blend;
        return p;
    };
    {
        gfx::DisplayList list;
        gfx::Canvas c(list, 64, 64);
        c.drawRect({0, 0, 64, 64}, solid(1, 0, 0, 1));
        c.drawRect({32, 0, 64, 64}, solid(0, 0, 1, 1));
        c.drawRect({0, 48, 16, 64}, solid(0, 1, 0, 128 / 255.0f, gfx::Blend::Src));
        // The submission goes through VulkanQueue and takes a ticket.
        const uint64_t before = queue.lastSubmittedTicket();
        CHECK(gpu->draw(list, surf) > before);
    }

    // The presenter samples the texture where it is: no copy, no readback.
    render::VulkanPresenter presenter(ctx);
    CHECK(presenter.init());
    ctx.frames().beginFrame();
    render::PresentFrame frame;
    render::PresentImage& img = frame.images.emplace_back(
        render::PresentImage::at1to1(surf->image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 64, 64));
    img.view = surf->view();
    frame.clearColor[0] = 1.0f; frame.clearColor[1] = 1.0f; frame.clearColor[2] = 1.0f; frame.clearColor[3] = 1.0f;
    CHECK(presenter.present(frame));
    std::vector<uint8_t> out;
    uint32_t w = 0, h = 0;
    CHECK(presenter.readbackPixels(out, w, h));
    CHECK(w == 64 && h == 64);
    if (w == 64 && h == 64) {
        const uint8_t* red = px(out, w, 8, 8);
        CHECK(red[0] == 255 && red[1] == 0 && red[2] == 0 && red[3] == 255);
        const uint8_t* blue = px(out, w, 48, 8);
        CHECK(blue[0] == 0 && blue[1] == 0 && blue[2] == 255 && blue[3] == 255);
        const uint8_t* green = px(out, w, 8, 56);  // half green over the white clear
        CHECK(near(green[0], 127) && green[1] == 255 && near(green[2], 127) && green[3] == 255);
    }

    // Read back (getImageData, capture) it holds the same pixels, and it is
    // drawn on again after the presenter sampled it.
    const auto fill = [&](gfx::Gpu& g, const gfx::TextureRef& to, float r, float gr, float b) {
        gfx::DisplayList list;
        gfx::Canvas c(list, to->width(), to->height());
        c.drawRect({0, 0, float(to->width()), float(to->height())}, solid(r, gr, b, 1));
        g.draw(list, to);
    };
    {
        std::vector<uint8_t> pixels(64 * 64 * 4);
        CHECK(gpu->read(*surf, {0, 0, 64, 64}, pixels.data(), 64 * 4));
        const uint8_t* blue = px(pixels, 64, 48, 8);
        CHECK(blue[0] == 0 && blue[1] == 0 && blue[2] == 255 && blue[3] == 255);
        const uint8_t* green = px(pixels, 64, 8, 56);
        CHECK(green[0] == 0 && near(green[1], 128) && green[2] == 0 && near(green[3], 128));
    }
    fill(*gpu, surf, 0, 1, 0);
    ctx.frames().beginFrame();
    CHECK(presenter.present(frame));
    CHECK(presenter.readbackPixels(out, w, h));
    if (w == 64 && h == 64) {
        const uint8_t* green = px(out, w, 48, 8);
        CHECK(green[0] == 0 && green[1] == 255 && green[2] == 0);
    }

    // Two threads draw with the one Gpu, each on its own texture (the raster
    // thread's layers and a main-thread canvas).
    gfx::TextureRef other;
    std::thread worker([&] {
        other = gpu->target(32, 32);
        for (int i = 0; i < 50 && other; ++i) fill(*gpu, other, 0, 0, i * 5 / 255.0f);
    });
    for (int i = 0; i < 50; ++i) fill(*gpu, surf, i * 5 / 255.0f, 0, 0);
    worker.join();
    CHECK(other != nullptr);
    if (other) {
        uint8_t a[4] = {}, b[4] = {};
        CHECK(gpu->read(*surf, {10, 10, 11, 11}, a, 4));
        CHECK(gpu->read(*other, {10, 10, 11, 11}, b, 4));
        CHECK(a[0] == 245 && a[2] == 0 && b[0] == 0 && b[2] == 245);
    }
    queue.waitIdle();
    gpu->collect();
}

} // namespace

int main() {
    // The pipeline cache goes to a directory of this run's own, so the first
    // context starts cold and the second must find what the first wrote.
    namespace fs = std::filesystem;
    const fs::path cacheDir = fs::temp_directory_path() / "bro_vulkan_test_pipeline_cache";
    std::error_code ec;
    fs::remove_all(cacheDir, ec);
#ifdef _WIN32
    _putenv_s("BRO_PIPELINE_CACHE_DIR", cacheDir.string().c_str());
#else
    setenv("BRO_PIPELINE_CACHE_DIR", cacheDir.string().c_str(), 1);
#endif

    testKernelShaders();
    std::string cacheFile;
    {
        render::VulkanContextConfig cfg;
        cfg.headless = true;
        render::VulkanContext ctx(cfg);
        if (!ctx.init()) {
            std::cerr << "FAILED: headless VulkanContext init" << std::endl;
            return 1;
        }
        std::cout << "Device: " << ctx.deviceProperties().deviceName << std::endl;
        CHECK(ctx.persistentPipelineCache().loadedBytes() == 0);
        cacheFile = ctx.persistentPipelineCache().path();
        testQueueAndFrames(ctx);
        testQueueThreads(ctx);
        testPresenterOffscreen(ctx);  // builds the presenter's blend pipeline
        testDrawing(ctx);
    }
    if (!cacheFile.empty() && !fs::exists(cacheFile)) {
        // Not written: the driver's cache data failed the header check
        // (lavapipe 26.2 returns a truncated header).
        std::cout << "[pipeline cache] SKIPPED (the driver gave no usable cache data)" << std::endl;
    } else {
        std::cout << "[pipeline cache] written at teardown, seeded on the next init" << std::endl;
        CHECK(!cacheFile.empty());
        render::VulkanContextConfig cfg;
        cfg.headless = true;
        render::VulkanContext ctx(cfg);
        CHECK(ctx.init());
        CHECK(ctx.persistentPipelineCache().path() == cacheFile);
        CHECK(ctx.persistentPipelineCache().loadedBytes() > 0);
    }
    fs::remove_all(cacheDir, ec);
    testSwapchain();

    const uint32_t validationErrors = render::vulkanValidationErrorCount();
    if (validationErrors > 0) {
        std::cerr << "FAILED: " << validationErrors << " Vulkan validation error(s)" << std::endl;
        return 1;
    }
    if (gFailures > 0) {
        std::cerr << "FAILED: " << gFailures << " check(s)" << std::endl;
        return 1;
    }
    std::cout << "bro_vulkan_test: all checks passed" << std::endl;
    return 0;
}
