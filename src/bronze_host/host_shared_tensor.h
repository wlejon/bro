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
