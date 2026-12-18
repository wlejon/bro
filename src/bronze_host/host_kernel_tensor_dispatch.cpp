#include "bronze_host/host_kernel_tensor.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"

#include "embed/embed.h"
#include "embed/embed_object_builder.h"

#include <brass/gpu/vulkan_driver.hpp>
#include <brokernel/api.h>
#include <brokernel/brokernel.h>
#include <brotensor/api.h>
#include <brotensor/kernel_interop.h>
#include <brotensor/runtime.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace ev = bronze::embed;
using Value = bronze::Value;

brotensor::Tensor* requireTensor(Value v, const char* what) {
    brotensor::Tensor* t = brotensor::api::getTensorFromHandle(v);
    if (!t) ev::throwTypeError(std::string(what) + ": expected a GpuTensor");
    return t;
}

bool parseTensorGridShape(Value v, uint32_t gridDim, brokernel::GridShape& out) {
    auto dimVal = [](Value d, uint32_t& res) -> bool {
        if (!d.isNumber()) return false;
        const double dv = d.asNumber();
        if (dv < 1.0 || dv > 4294967295.0) return false;
        res = static_cast<uint32_t>(dv);
        return true;
    };
    if (v.isNumber()) {
        uint32_t w = 1;
        if (!dimVal(v, w)) return false;
        out = brokernel::GridShape(w, 1, 1);
        return true;
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!lenV.isNumber()) return false;
    const uint32_t n = static_cast<uint32_t>(lenV.asNumber());
    if (n == 0 || n > 3 || (gridDim > 0 && n > gridDim)) return false;
    uint32_t dims[3] = {1, 1, 1};
    for (uint32_t i = 0; i < n; ++i) {
        if (!dimVal(ev::getElement(arr.get(), i), dims[i])) return false;
    }
    out = brokernel::GridShape(dims[0], dims[1], dims[2]);
    return true;
}

brokernel::KernelArg makeScalarOrVecKernelArg(const brokernel::KernelParamInfo& p, Value v) {
    if (p.role == brokernel::ParamRole::Scalar) {
        switch (p.type.scalar) {
            case brokernel::ScalarKind::F32: return brokernel::KernelArg(static_cast<float>(ev::toDouble(v)));
            case brokernel::ScalarKind::F64: return brokernel::KernelArg(ev::toDouble(v));
            case brokernel::ScalarKind::U32: return brokernel::KernelArg(static_cast<uint32_t>(ev::toUint64(v)));
            case brokernel::ScalarKind::I64: return brokernel::KernelArg(ev::toInt64(v));
            case brokernel::ScalarKind::U64: return brokernel::KernelArg(ev::toUint64(v));
            case brokernel::ScalarKind::Bool: return brokernel::KernelArg(ev::toBool(v));
            default: return brokernel::KernelArg(static_cast<int32_t>(ev::toInt64(v)));
        }
    }
    const uint32_t dim = p.type.dimension;
    if (!ev::isObject(v)) {
        ev::throwTypeError("bro.kernel.dispatchTensors: parameter '" + p.name + "' requires a vector array");
        return brokernel::KernelArg(0);
    }
    ev::Persistent arr(v);
    double vals[4] = {0.0, 0.0, 0.0, 0.0};
    for (uint32_t c = 0; c < std::min(dim, 4u); ++c) {
        vals[c] = ev::toDouble(ev::getElement(arr.get(), c));
    }
    if (p.type.scalar == brokernel::ScalarKind::F64) {
        if (dim == 2) return brokernel::KernelArg::vec2d(vals[0], vals[1]);
        if (dim == 3) return brokernel::KernelArg::vec3d(vals[0], vals[1], vals[2]);
        return brokernel::KernelArg::vec4d(vals[0], vals[1], vals[2], vals[3]);
    }
    if (p.type.scalar == brokernel::ScalarKind::I32 || p.type.scalar == brokernel::ScalarKind::U32) {
        if (dim == 2) return brokernel::KernelArg::vec2i(int32_t(vals[0]), int32_t(vals[1]));
        if (dim == 3) return brokernel::KernelArg::vec3i(int32_t(vals[0]), int32_t(vals[1]), int32_t(vals[2]));
        return brokernel::KernelArg::vec4i(int32_t(vals[0]), int32_t(vals[1]), int32_t(vals[2]), int32_t(vals[3]));
    }
    if (dim == 2) return brokernel::KernelArg::vec2f(float(vals[0]), float(vals[1]));
    if (dim == 3) return brokernel::KernelArg::vec3f(float(vals[0]), float(vals[1]), float(vals[2]));
    return brokernel::KernelArg::vec4f(float(vals[0]), float(vals[1]), float(vals[2]), float(vals[3]));
}

std::string parsePtxEntryName(const std::string& ptx, const std::string& fallback) {
    size_t pos = ptx.find(".entry");
    while (pos != std::string::npos) {
        const size_t after = pos + 6;
        if (after < ptx.size() && std::isspace(static_cast<unsigned char>(ptx[after]))) {
            size_t start = after;
            while (start < ptx.size() && std::isspace(static_cast<unsigned char>(ptx[start]))) ++start;
            size_t end = start;
            while (end < ptx.size() && !std::isspace(static_cast<unsigned char>(ptx[end])) &&
                   ptx[end] != '(' && ptx[end] != '{') {
                ++end;
            }
            if (end > start) return ptx.substr(start, end - start);
        }
        pos = ptx.find(".entry", pos + 6);
    }
    return fallback;
}

bool dispatchPtxOnBrotensor(brotensor::Device cudaDev, const brokernel::CompiledKernel& k,
                            const brokernel::GpuLaunch& launch, std::string* err) {
    const std::string& ptx = k.ensure_ptx(err);
    if (ptx.empty()) {
        if (err && err->empty()) *err = "kernel '" + k.name + "' has no PTX build";
        return false;
    }
    if (!brotensor::interop::cuda_ptx_dispatch_available(cudaDev)) {
        if (err) *err = "brotensor CUDA PTX dispatch is unavailable";
        return false;
    }
    const std::string entry = parsePtxEntryName(ptx, k.name);
    std::vector<uint64_t> paramSlots(launch.args.size());
    std::vector<void*> paramPtrs(launch.args.size());
    for (size_t i = 0; i < launch.args.size(); ++i) {
        paramSlots[i] = launch.args[i].bits();
        paramPtrs[i] = &paramSlots[i];
    }
    brotensor::interop::PtxDispatchDesc desc;
    desc.ptx = ptx.c_str();
    desc.ptx_bytes = ptx.size() + 1;
    desc.entry_name = entry.c_str();
    for (int i = 0; i < 3; ++i) {
        desc.local_size[i] = launch.local_size[i];
        desc.groups[i] = launch.groups[i];
    }
    desc.kernel_params = paramPtrs.empty() ? nullptr : paramPtrs.data();
    return brotensor::interop::dispatch_ptx(cudaDev, desc, err);
}

bool dispatchMslOnBrotensor(brotensor::Device metalDev, const brokernel::CompiledKernel& k,
                            const brokernel::GpuLaunch& launch, std::string* err) {
    const brokernel::MslArtifact& art = k.ensure_msl(err);
    if (art.source.empty()) {
        if (err && err->empty()) *err = "kernel '" + k.name + "' has no MSL build";
        return false;
    }
    if (!brotensor::interop::metal_msl_dispatch_available(metalDev)) {
        if (err) *err = "brotensor Metal MSL dispatch is unavailable";
        return false;
    }
    if (k.spirv.params.size() != launch.args.size()) {
        if (err) {
            *err = "kernel '" + k.name + "' MIR parameter count (" + std::to_string(k.spirv.params.size()) +
                   ") mismatches launch args (" + std::to_string(launch.args.size()) + ")";
        }
        return false;
    }

    std::vector<const void*> bufPtrs;
    bufPtrs.reserve(art.num_buffers);
    std::vector<uint8_t> scalarBuf(art.scalar_params_bytes, 0);
    size_t scalarIdx = 0;

    for (size_t i = 0; i < launch.args.size(); ++i) {
        if (k.spirv.params[i].type.is_pointer()) {
            bufPtrs.push_back(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(launch.args[i].bits())));
        } else {
            if (scalarIdx >= art.scalar_param_offsets.size()) {
                if (err) *err = "kernel '" + k.name + "' MSL scalar parameter offset count mismatch";
                return false;
            }
            const uint32_t off = art.scalar_param_offsets[scalarIdx++];
            const uint32_t sz = (k.spirv.params[i].size == 8u) ? 8u : 4u;
            if (static_cast<size_t>(off) + sz > scalarBuf.size()) {
                if (err) *err = "kernel '" + k.name + "' MSL scalar parameter overflow";
                return false;
            }
            const uint64_t bits = launch.args[i].bits();
            std::memcpy(scalarBuf.data() + off, &bits, sz);
        }
    }

    if (bufPtrs.size() != art.num_buffers || scalarIdx != art.scalar_param_offsets.size()) {
        if (err) {
            *err = "kernel '" + k.name + "' MSL ABI mismatch (buffers=" + std::to_string(bufPtrs.size()) +
                   "/" + std::to_string(art.num_buffers) + ", scalars=" + std::to_string(scalarIdx) +
                   "/" + std::to_string(art.scalar_param_offsets.size()) + ")";
        }
        return false;
    }

    brotensor::interop::MslDispatchDesc desc;
    desc.msl = art.source.c_str();
    desc.msl_bytes = art.source.size();
    desc.entry_name = art.entry_name.empty() ? k.name.c_str() : art.entry_name.c_str();
    for (int i = 0; i < 3; ++i) {
        desc.local_size[i] = launch.local_size[i];
        desc.groups[i] = launch.groups[i];
    }
    desc.buffer_ptrs = bufPtrs.empty() ? nullptr : bufPtrs.data();
    desc.buffer_count = static_cast<uint32_t>(bufPtrs.size());
    desc.scalar_data = scalarBuf.empty() ? nullptr : scalarBuf.data();
    desc.scalar_bytes = static_cast<uint32_t>(scalarBuf.size());
    desc.scalar_buffer_index = static_cast<uint32_t>(bufPtrs.size());
    return brotensor::interop::dispatch_msl(metalDev, desc, err);
}

struct SandboxCacheEntry {
    bool passed = false;
    std::string diagnostic;
};

std::mutex& sandboxCacheMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<uint64_t, SandboxCacheEntry>& sandboxCacheMap() {
    static std::unordered_map<uint64_t, SandboxCacheEntry> m;
    return m;
}

bool checkKernelSandboxCached(const brokernel::CompiledKernel& k, std::string& diag) {
    if (k.code_hash != 0) {
        std::lock_guard<std::mutex> lk(sandboxCacheMutex());
        auto it = sandboxCacheMap().find(k.code_hash);
        if (it != sandboxCacheMap().end()) {
            diag = it->second.diagnostic;
            return it->second.passed;
        }
    }
    std::string r_err;
    if (k.precomputed_sandbox_.has_value() && k.precomputed_sandbox_->passed &&
        k.verify_proof_receipt(&r_err)) {
        diag = k.precomputed_sandbox_->diagnostic;
        if (k.code_hash != 0) {
            std::lock_guard<std::mutex> lk(sandboxCacheMutex());
            sandboxCacheMap().emplace(k.code_hash, SandboxCacheEntry{true, diag});
        }
        return true;
    }
    const auto rep = k.verify_sandbox();
    diag = rep.diagnostic;
    if (k.code_hash != 0) {
        std::lock_guard<std::mutex> lk(sandboxCacheMutex());
        sandboxCacheMap().emplace(k.code_hash, SandboxCacheEntry{rep.passed, diag});
    }
    return rep.passed;
}

Value dispatchTensorsImpl(std::span<const Value> args, bool requireSandbox, const char* fnName) {
    if (args.size() < 2) {
        return ev::throwTypeError(std::string(fnName) + ": expects (kernel, gridShape, ...args)");
    }
    std::shared_ptr<const brokernel::CompiledKernel> k = brokernel::api::kernelOf(args[0]);
    if (!k) return ev::throwTypeError(std::string(fnName) + ": argument 0 must be a Kernel");
    if (requireSandbox) {
        std::string sbDiag;
        if (!checkKernelSandboxCached(*k, sbDiag)) {
            return ev::throwError(std::string(fnName) + ": kernel '" + k->name +
                                  "' failed sandbox verification: " + sbDiag);
        }
    }
    if (k->stage != brokernel::Stage::Compute || k->grid_dim == 0) {
        return ev::throwTypeError(std::string(fnName) + ": kernel must be a @compute @grid(D) kernel");
    }
    if (!k->return_type.is_void()) {
        return ev::throwTypeError(std::string(fnName) + ": kernel must write outputs to tensor store(s) and return void");
    }
    if (!k->block_bindings.empty()) {
        return ev::throwTypeError(std::string(fnName) + ": descriptor-bound @binding uniforms/buffers are not supported");
    }

    brokernel::GridShape shape;
    if (!parseKernelTensorGridShape(args[1], k->grid_dim, shape)) {
        return ev::throwRangeError(std::string(fnName) + ": invalid gridShape");
    }

    std::vector<const brokernel::KernelParamInfo*> passed;
    for (const auto& p : k->params) {
        if (!brokernel::is_bound_param(p.role)) passed.push_back(&p);
    }
    if (args.size() - 2 != passed.size()) {
        return ev::throwTypeError(std::string(fnName) + ": kernel '" + k->name + "' expects " +
                                  std::to_string(passed.size()) + " argument(s)");
    }

    std::vector<ev::Persistent> heldArgs;
    heldArgs.reserve(passed.size());
    for (size_t i = 0; i < passed.size(); ++i) heldArgs.emplace_back(args[2 + i]);

    std::vector<KernelDispatchItem> items(passed.size());
    for (size_t i = 0; i < passed.size(); ++i) {
        const brokernel::KernelParamInfo& p = *passed[i];
        Value av = heldArgs[i].get();
        if (p.role == brokernel::ParamRole::Store || p.role == brokernel::ParamRole::Stencil) {
            items[i].tensor = requireTensor(av, fnName);
        } else {
            items[i].scalarArg = makeKernelScalarOrVecArg(p, av, fnName);
        }
    }

    // Tensors on different backends are a wrong argument, not a failed dispatch.
    int backend = -1;
    for (const auto& it : items) {
        if (!it.tensor) continue;
        const int b = static_cast<int>(brotensor::interop::view(*it.tensor).device.type);
        if (backend >= 0 && b != backend) {
            return ev::throwTypeError(std::string(fnName) + ": cannot mix tensors across backends in one dispatch");
        }
        backend = b;
    }

    std::string err;
    if (!dispatchCompiledKernelOnTensors(*k, shape, items, requireSandbox, &err)) {
        return ev::throwError(std::string(fnName) + ": " + err);
    }
    return ev::undefined();
}


} // namespace

bronze::Value js_kernelDispatchTensors(bronze::Value, std::span<const bronze::Value> args) {
    return dispatchTensorsImpl(args, false, "bro.kernel.dispatchTensors");
}

bronze::Value js_kernelDispatchTensorsVerified(bronze::Value, std::span<const bronze::Value> args) {
    return dispatchTensorsImpl(args, true, "bro.kernel.dispatchTensorsVerified");
}

bool parseKernelTensorGridShape(bronze::Value v, uint32_t gridDim, brokernel::GridShape& out) {
    return parseTensorGridShape(v, gridDim, out);
}

brokernel::KernelArg makeKernelScalarOrVecArg(const brokernel::KernelParamInfo& p, bronze::Value v,
                                              const char* /*fnName*/) {
    return makeScalarOrVecKernelArg(p, v);
}

bool dispatchCompiledKernelOnTensors(const brokernel::CompiledKernel& k,
                                     brokernel::GridShape shape,
                                     std::span<const KernelDispatchItem> items,
                                     bool requireBoundsCheck,
                                     std::string* err) {
    std::vector<const brokernel::KernelParamInfo*> passed;
    for (const auto& p : k.params) {
        if (!brokernel::is_bound_param(p.role)) passed.push_back(&p);
    }
    if (items.size() != passed.size()) {
        if (err) {
            *err = "kernel '" + k.name + "' expects " + std::to_string(passed.size()) +
                   " argument(s), got " + std::to_string(items.size());
        }
        return false;
    }

    bool sawVulkan = false, sawCuda = false, sawMetal = false, sawCpu = false;
    brotensor::Device gpuDev = brotensor::Device::CPU;
    std::vector<brokernel::KernelArg> kargs;
    kargs.reserve(passed.size());

    for (size_t i = 0; i < passed.size(); ++i) {
        const brokernel::KernelParamInfo& p = *passed[i];
        if (p.role == brokernel::ParamRole::Store || p.role == brokernel::ParamRole::Stencil) {
            if (!items[i].tensor) {
                if (err) *err = "parameter '" + p.name + "' requires a GpuTensor";
                return false;
            }
            const auto v = brotensor::interop::view(*items[i].tensor);
            if (v.is_vulkan()) {
                if (sawCuda || sawMetal || sawCpu) {
                    if (err) *err = "cannot mix tensors across backends in one dispatch";
                    return false;
                }
                if (sawVulkan && v.device.index != gpuDev.index) {
                    if (err) *err = "tensors must reside on the same Vulkan device";
                    return false;
                }
                sawVulkan = true;
                gpuDev = v.device;
                if (v.bytes > 0 && v.device_address == 0) {
                    if (err) *err = "Vulkan tensor has no BDA device address";
                    return false;
                }
                kargs.push_back(brokernel::KernelArg::device(v.device_address, v.bytes, v.bytes));
            } else if (v.is_cuda()) {
                if (sawVulkan || sawMetal || sawCpu) {
                    if (err) *err = "cannot mix tensors across backends in one dispatch";
                    return false;
                }
                if (sawCuda && v.device.index != gpuDev.index) {
                    if (err) *err = "tensors must reside on the same CUDA device";
                    return false;
                }
                sawCuda = true;
                gpuDev = v.device;
                if (v.bytes > 0 && v.device_address == 0) {
                    if (err) *err = "CUDA tensor has no device pointer";
                    return false;
                }
                kargs.push_back(brokernel::KernelArg::device(v.device_address, v.bytes, v.bytes));
            } else if (v.is_metal()) {
                if (sawVulkan || sawCuda || sawCpu) {
                    if (err) *err = "cannot mix tensors across backends in one dispatch";
                    return false;
                }
                if (sawMetal && v.device.index != gpuDev.index) {
                    if (err) *err = "tensors must reside on the same Metal device";
                    return false;
                }
                sawMetal = true;
                gpuDev = v.device;
                if (v.bytes > 0 && v.device_address == 0) {
                    if (err) *err = "Metal tensor has no buffer handle";
                    return false;
                }
                kargs.push_back(brokernel::KernelArg::device(v.device_address, v.bytes, v.bytes));
            } else if (!v.is_gpu()) {
                if (sawVulkan || sawCuda || sawMetal) {
                    if (err) *err = "cannot mix tensors across backends in one dispatch";
                    return false;
                }
                sawCpu = true;
                kargs.push_back(brokernel::KernelArg::buffer(v.host_ptr, v.bytes));
            } else {
                if (err) *err = "tensor GPU backend does not support zero-copy kernel dispatch";
                return false;
            }
        } else {
            kargs.push_back(items[i].scalarArg);
        }
    }

    if (requireBoundsCheck) {
        std::string boundsErr;
        if (!k.verify_dispatch_bounds(shape, kargs, &boundsErr)) {
            if (err) *err = "kernel '" + k.name + "' failed dispatch bounds check: " + boundsErr;
            return false;
        }
    }

    if (sawVulkan) {
        brokernel::GpuLaunch launch;
        if (!k.gpu_launch(shape, kargs, 0, launch, err)) return false;
        return dispatchSpirvOnBrotensor(gpuDev, k.spirv, launch, err);
    }
    if (sawCuda) {
        brokernel::GpuLaunch launch;
        if (!k.gpu_launch(shape, kargs, 0, launch, err)) return false;
        return dispatchPtxOnBrotensor(gpuDev, k, launch, err);
    }
    if (sawMetal) {
        brokernel::GpuLaunch launch;
        if (!k.gpu_launch(shape, kargs, 0, launch, err)) return false;
        return dispatchMslOnBrotensor(gpuDev, k, launch, err);
    }
    return k.dispatch_cpu(shape, kargs, nullptr, err);
}


} // namespace bro::bronze_host
