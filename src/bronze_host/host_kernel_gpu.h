#pragma once

#include "embed/embed.h"

#include <cstddef>
#include <memory>
#include <string>

namespace bro::engine { class Engine; }
namespace bro::render { class ComputeBuffer; class ComputeReadback; class VulkanCompute; class VulkanContext; }
namespace brokernel::api { class GpuBuffer; }

namespace bro::bronze_host {

/// The engine buffer behind a KernelBuffer (bro.kernel.createBuffer), for
/// the engine to read in place (a custom shader's `buffer`); null for any
/// other value, a view included.
std::shared_ptr<render::ComputeBuffer> computeBufferOf(bronze::Value v);
/// The same for a buffer createEngineBuffer made (null for a view).
std::shared_ptr<render::ComputeBuffer> computeBufferOf(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer);
/// Like computeBufferOf, but also unwraps a KernelBufferView and adds its
/// byte offset into `ioByteOffset`.
std::shared_ptr<render::ComputeBuffer> computeBufferWithOffset(bronze::Value v, uint64_t& ioByteOffset);
std::shared_ptr<render::ComputeBuffer> computeBufferWithOffset(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer,
                                                               uint64_t& ioByteOffset);

/// A KernelBuffer's storage made by the engine (brokernel::api::bufferValue
/// gives the script one), reading zero; null (and `err`) without a device.
std::shared_ptr<brokernel::api::GpuBuffer> createEngineBuffer(size_t bytes, std::string* err);

/// Wraps an existing engine ComputeBuffer (e.g. from createExportedBuffer) as a
/// brokernel::api::GpuBuffer so computeBufferOf/computeBufferWithOffset return it.
std::shared_ptr<brokernel::api::GpuBuffer> wrapEngineComputeBuffer(std::shared_ptr<render::ComputeBuffer> buffer);

/// `bytes` of an engine buffer from byte `offset`, as a buffer of its own: a
/// store passed it stays inside that range. Null when `buffer` is not one
/// createEngineBuffer made or the range leaves it.
std::shared_ptr<brokernel::api::GpuBuffer> engineBufferView(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer,
                                                            size_t offset, size_t bytes);

/// `bytes` of an engine buffer from byte `offset` copied to the host without
/// waiting, after the work recorded so far (render::ComputeReadback): null
/// when `buffer` is not one createEngineBuffer made, the range leaves it, or
/// there is no device.
std::shared_ptr<render::ComputeReadback> engineReadLater(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer,
                                                         size_t offset, size_t bytes);

/// The engine's compute stream that bro.kernel dispatches into; null without
/// a device.
render::VulkanCompute* engineCompute();

/// The engine's VulkanContext backing bro.kernel; null without a device.
render::VulkanContext* engineVulkanContext();

/// bro.kernel's GPU half: kernels dispatched on the engine's own Vulkan
/// device, in its graphics stream (render::VulkanCompute), into buffers the
/// rest of the engine can read. Sets brokernel's device for the main thread
/// before its realms install bro.kernel; none without a GPU (Workers have
/// none either), and then `bro.kernel.gpu` is false.
void installKernelGpu(engine::Engine& engine);

/// bro.kernel.background(fn) (kernel-api.js): fn's GPU work recorded into
/// the background stream (render::VulkanCompute::beginBackground), run in
/// the gap after the frame; returns a BackgroundJob whose `done` turns true once the GPU
/// has done it. Mounted on bro.kernel per realm, after installKernel; it
/// throws without a device.
void installKernelBackground();

} // namespace bro::bronze_host
