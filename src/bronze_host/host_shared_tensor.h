#pragma once
// Zero-copy shared GPU/host buffer <-> brotensor GpuTensor allocation & lookup.

#include "embed/embed.h"

#include <brotensor/tensor.h>

#include <memory>
#include <string>

namespace bro::render { class ComputeBuffer; }

namespace bro::bronze_host {

struct SharedTensorAllocation {
    std::shared_ptr<render::ComputeBuffer> computeBuffer;
    bronze::Value bufferJs = bronze::embed::undefined();
    bronze::Value tensorJs = bronze::embed::undefined();
    brotensor::Device device = brotensor::Device::CPU;
    size_t byteLength = 0;
    bool zeroCopy = false;
    /// Why a buffer asked for on a GPU device is not zero-copy (empty when it
    /// is, or when the device asked for was the CPU): the tensor's GPU and the
    /// engine's Vulkan device are not one device, or the engine cannot export
    /// memory, or an export or import failed.
    std::string why;
};

/// Allocates a single physical buffer shared zero-copy between bro's engine
/// ComputeBuffer (KernelBuffer) and brotensor's GpuTensor (Vulkan BDA / CUDA / CPU).
bool createZeroCopySharedTensor(int rows, int cols, brotensor::Dtype dt, brotensor::Device dev,
                                SharedTensorAllocation& out, std::string* err = nullptr);

/// If `t` is a zero-copy view created by `createZeroCopySharedTensor`, returns its
/// underlying engine ComputeBuffer (so `bro.kernel.fromTensor(t)` returns a true engine KernelBuffer).
std::shared_ptr<render::ComputeBuffer> lookupSharedComputeBufferForTensor(const brotensor::Tensor& t);

/// Mounts `bro.tensor.createSharedBuffer` onto `bro.tensor`.
void installSharedTensorOnTensor();

/// Mounts `bro.kernel.createSharedTensor` onto `bro.kernel`.
void installSharedTensorOnKernel();

} // namespace bro::bronze_host
