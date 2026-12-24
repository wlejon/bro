#pragma once
// With GPU=1 in the environment a program sets the GPU's drawing beside the
// CPU's rather than the CPU's beside Skia's.
#include "gfx/cpu.h"
#include "gfx/gpu.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "render/kernel_shader.h"
#include <cstdlib>
#include <chrono>
struct OnGpu {
    bro::render::VulkanContext vk;
    std::unique_ptr<bro::gfx::Gpu> gpu;
    static bro::render::VulkanContextConfig config() {
        bro::render::VulkanContextConfig c;
        c.headless = true;
        c.enableValidation = getenv("BRO_VK_VALIDATION") != nullptr;
        return c;
    }
    OnGpu() : vk(config()) {
        bro::render::configureKernelCache();
        if (vk.init()) gpu = bro::gfx::Gpu::make(vk);
        if (!gpu) { printf("no GPU\n"); exit(1); }
    }
    ~OnGpu() { gpu.reset(); if (uint32_t n = bro::render::vulkanValidationErrorCount()) printf("%u validation errors\n", n); }
};
// `list` onto `ours`; with GPU=1 onto `other`, and the GPU's onto `ours`. Milliseconds.
inline double drawOurs(const bro::gfx::DisplayList& list, std::vector<uint8_t>& ours, uint8_t* other, int w, int h) {
    static const bool on = getenv("GPU") != nullptr;
    auto t0 = std::chrono::steady_clock::now();
    auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    if (!on) {
        bro::gfx::draw(list, {ours.data(), size_t(w) * 4, {0, 0, w, h}});
        return ms();
    }
    std::fill(other, other + size_t(w) * h * 4, uint8_t{0});
    bro::gfx::draw(list, {other, size_t(w) * 4, {0, 0, w, h}});
    static OnGpu g;
    const bro::gfx::TextureRef t = g.gpu->target(w, h);
    t0 = std::chrono::steady_clock::now();
    g.gpu->draw(list, t);
    const double took = ms();
    g.gpu->read(*t, {0, 0, w, h}, ours.data(), size_t(w) * 4);
    return took;
}
