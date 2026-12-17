#pragma once
// Tensor <-> KernelBuffer interop (`bro.kernel.fromTensor`, `toTensor`, `copyToTensor`, `copyFromTensor`, `dispatchTensors`).

#include <brokernel/brokernel.h>
#include "embed/embed.h"

#include <cstdint>
#include <span>
#include <string>

#include <brotensor/tensor.h>

namespace brass::target { struct SpirvKernel; }

namespace bro::bronze_host {

void installKernelTensorInterop();

struct BrotensorVkBinding {
    brotensor::Device device = brotensor::Device::CPU;
    uint64_t baseAddr = 0;
    size_t bytes = 0;
    brotensor::Tensor* tensor = nullptr;
};

bool lookupBrotensorVulkanAddress(uint64_t addr, brotensor::Device& outDev);
bool lookupBrotensorVulkanBuffer(uint64_t addr, BrotensorVkBinding& out);
bool dispatchSpirvOnBrotensor(brotensor::Device vkDev, const brass::target::SpirvKernel& spirv,
                              const brokernel::GpuLaunch& launch, std::string* err);

struct KernelDispatchItem {
    brotensor::Tensor* tensor = nullptr;  // non-null for Store/Stencil param
    brokernel::KernelArg scalarArg{0};    // used when tensor == nullptr
};

bool parseKernelTensorGridShape(bronze::Value v, uint32_t gridDim, brokernel::GridShape& out);
brokernel::KernelArg makeKernelScalarOrVecArg(const brokernel::KernelParamInfo& p, bronze::Value v,
                                              const char* fnName = "bro.kernel.dispatchTensors");

bool dispatchCompiledKernelOnTensors(const brokernel::CompiledKernel& k,
                                     brokernel::GridShape shape,
                                     std::span<const KernelDispatchItem> items,
                                     bool requireBoundsCheck,
                                     std::string* err);

} // namespace bro::bronze_host
