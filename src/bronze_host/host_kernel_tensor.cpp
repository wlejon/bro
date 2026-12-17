#include "bronze_host/host_kernel_tensor.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_js_modules.h"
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

class TensorKernelBuffer;

struct TensorRegEntry {
    size_t bytes = 0;
    brotensor::Device device = brotensor::Device::CPU;
    std::vector<TensorKernelBuffer*> owners;
};

std::mutex& tensorRegMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<uint64_t, TensorRegEntry>& tensorRegMap() {
    static std::unordered_map<uint64_t, TensorRegEntry> map;
    return map;
}

void registerTensorVkAddress(uint64_t addr, size_t bytes, brotensor::Device dev, TensorKernelBuffer* owner) {
    if (addr == 0) return;
    std::lock_guard<std::mutex> lk(tensorRegMutex());
    auto& e = tensorRegMap()[addr];
    e.bytes = std::max(e.bytes, bytes);
    e.device = dev;
    if (owner) e.owners.push_back(owner);
}

void unregisterTensorVkAddress(uint64_t addr, TensorKernelBuffer* owner) {
    if (addr == 0) return;
    std::lock_guard<std::mutex> lk(tensorRegMutex());
    auto& m = tensorRegMap();
    auto it = m.find(addr);
    if (it == m.end()) return;
    auto& v = it->second.owners;
    v.erase(std::remove(v.begin(), v.end(), owner), v.end());
    if (v.empty()) {
        m.erase(it);
    }
}

class TensorKernelBuffer final : public brokernel::api::GpuBuffer {
public:
    TensorKernelBuffer(Value jsTensorVal, brotensor::Tensor* t, const brotensor::interop::TensorBufferView& v)
        : jsTensor_(jsTensorVal),
          bytes_(v.bytes),
          isVulkan_(v.is_vulkan() && v.device_address != 0),
          address_(isVulkan_ ? v.device_address : 0),
          device_(v.device) {
        (void)t;
        if (isVulkan_) {
            registerTensorVkAddress(address_, std::max<size_t>(bytes_, 4), device_, this);
        }
    }

    ~TensorKernelBuffer() override {
        if (isVulkan_) {
            unregisterTensorVkAddress(address_, this);
        }
    }

    uint64_t address() const override { return address_; }
    size_t bytes() const override { return bytes_; }
    size_t capacity() const override { return bytes_; }
    brokernel::api::BufferResidency residency() const override {
        return isVulkan_ ? brokernel::api::BufferResidency::Gpu : brokernel::api::BufferResidency::Host;
    }
    void* hostDataForCpu() override { return hostPtr(); }
    bool prepareForCpu(std::string* err) override {
        if (hostPtr() != nullptr || bytes_ == 0) return true;
        if (err) *err = "TensorKernelBuffer is GPU-resident";
        return false;
    }

    brotensor::Tensor* tensorPtr() const {
        return brotensor::api::getTensorFromHandle(jsTensor_.get());
    }

    bool write(size_t offset, const void* data, size_t n, std::string* err) override {
        if (offset > bytes_ || n > (bytes_ - offset)) {
            if (err) *err = "TensorKernelBuffer write out of bounds";
            return false;
        }
        if (n == 0) return true;
        if (void* host = hostPtr()) {
            std::memcpy(static_cast<uint8_t*>(host) + offset, data, n);
            return true;
        }
        brotensor::Tensor* t = tensorPtr();
        if (!t) {
            if (err) *err = "TensorKernelBuffer backing tensor is no longer valid";
            return false;
        }
        if (offset == 0 && n == bytes_) {
            return brotensor::interop::copy_bytes_to_tensor(data, n, *t, err);
        }
        std::vector<uint8_t> staging(bytes_);
        if (!brotensor::interop::copy_bytes_from_tensor(*t, staging.data(), bytes_, err)) return false;
        std::memcpy(staging.data() + offset, data, n);
        return brotensor::interop::copy_bytes_to_tensor(staging.data(), bytes_, *t, err);
    }

    bool read(size_t offset, void* out, size_t n, std::string* err) override {
        if (offset > bytes_ || n > (bytes_ - offset)) {
            if (err) *err = "TensorKernelBuffer read out of bounds";
            return false;
        }
        if (n == 0) return true;
        if (const void* host = hostPtr()) {
            std::memcpy(out, static_cast<const uint8_t*>(host) + offset, n);
            return true;
        }
        brotensor::Tensor* t = tensorPtr();
        if (!t) {
            if (err) *err = "TensorKernelBuffer backing tensor is no longer valid";
            return false;
        }
        if (offset == 0 && n == bytes_) {
            return brotensor::interop::copy_bytes_from_tensor(*t, out, n, err);
        }
        std::vector<uint8_t> staging(bytes_);
        if (!brotensor::interop::copy_bytes_from_tensor(*t, staging.data(), bytes_, err)) return false;
        std::memcpy(out, staging.data() + offset, n);
        return true;
    }

private:
    // A CPU tensor's storage as it is now, read from the tensor on each use:
    // upload() gives the tensor new storage, and a pointer kept from when
    // the buffer was made would read and write the old allocation.
    void* hostPtr() const {
        if (isVulkan_) return nullptr;
        brotensor::Tensor* t = tensorPtr();
        if (!t) return nullptr;
        const auto v = brotensor::interop::view(*t);
        return !v.is_gpu() ? v.host_ptr : v.uma_host_ptr;
    }

    ev::Persistent jsTensor_;
    size_t bytes_ = 0;
    bool isVulkan_ = false;
    uint64_t address_ = 0;
    brotensor::Device device_ = brotensor::Device::CPU;
};

bool sameTensorBacking(const brokernel::api::GpuBuffer& kb, const brotensor::Tensor& t) {
    if (auto sharedCb = lookupSharedComputeBufferForTensor(t)) {
        uint64_t off = 0;
        if (auto kbCb = computeBufferWithOffset(std::shared_ptr<brokernel::api::GpuBuffer>(
                const_cast<brokernel::api::GpuBuffer*>(&kb), [](brokernel::api::GpuBuffer*) {}), off);
            kbCb && kbCb.get() == sharedCb.get() && off == 0) {
            return true;
        }
    }
    const auto* tkb = dynamic_cast<const TensorKernelBuffer*>(&kb);
    if (!tkb) return false;
    if (tkb->tensorPtr() == &t) return true;
    const auto v = brotensor::interop::view(t);
    if (v.is_vulkan() && tkb->address() != 0 && v.device_address == tkb->address()) return true;
    if (!v.is_gpu() && tkb->address() == 0 && v.host_ptr != nullptr &&
        v.host_ptr == const_cast<TensorKernelBuffer*>(tkb)->hostDataForCpu()) {
        return true;
    }
    return false;
}

brotensor::Tensor* requireTensor(Value v, const char* what) {
    brotensor::Tensor* t = brotensor::api::getTensorFromHandle(v);
    if (!t) ev::throwTypeError(std::string(what) + ": expected a GpuTensor");
    return t;
}

std::shared_ptr<brokernel::api::GpuBuffer> requireKernelBuffer(Value v, const char* what) {
    auto b = brokernel::api::bufferOf(v);
    if (!b) ev::throwTypeError(std::string(what) + ": expected a KernelBuffer");
    return b;
}

Value getKernelRoot(const char* what) {
    auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) ev::throwError(std::string(what) + ": missing bro global");
    Value kernel = ev::getProperty(bro.value, "kernel");
    if (!ev::isObject(kernel)) ev::throwError(std::string(what) + ": missing bro.kernel");
    return kernel;
}

bool parseTensorDtype(const std::string& s, brotensor::Dtype& out) {
    if (s == "f32" || s == "fp32" || s == "float32") { out = brotensor::Dtype::FP32; return true; }
    if (s == "f64" || s == "fp64" || s == "float64") { out = brotensor::Dtype::F64; return true; }
    if (s == "i32" || s == "int32") { out = brotensor::Dtype::INT32; return true; }
    if (s == "i8" || s == "int8" || s == "u8" || s == "uint8") { out = brotensor::Dtype::INT8; return true; }
    if (s == "f16" || s == "fp16" || s == "float16") { out = brotensor::Dtype::FP16; return true; }
    if (s == "bf16" || s == "bfloat16") { out = brotensor::Dtype::BF16; return true; }
    return false;
}

bool parseTensorDevice(const std::string& s, brotensor::Device& out) {
    if (s == "cpu") { out = brotensor::Device::CPU; return true; }
    if (s == "vulkan" || s == "vk") { out = brotensor::Device::vulkan(0); return true; }
    if (s == "cuda") { out = brotensor::Device::cuda(0); return true; }
    if (s == "metal") { out = brotensor::Device::metal(0); return true; }
    if (s == "auto") { out = brotensor::default_device(); return true; }
    return false;
}

Value js_kernelFromTensor(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.kernel.fromTensor: expects (tensor, options?)");
    brotensor::Tensor* t = requireTensor(args[0], "bro.kernel.fromTensor");
    const auto view = brotensor::interop::view(*t);

    bool forceCopy = false;
    bool hasExplicitResidency = false;
    std::string residency;
    if (args.size() >= 2 && ev::isObject(args[1])) {
        ev::Persistent opts(args[1]);
        Value cval = ev::getProperty(opts.get(), "copy");
        if (!cval.isUndefined()) forceCopy = ev::toBool(cval);
        Value zval = ev::getProperty(opts.get(), "zeroCopy");
        if (!zval.isUndefined() && !ev::toBool(zval)) forceCopy = true;
        Value rval = ev::getProperty(opts.get(), "residency");
        if (ev::isString(rval)) {
            residency = ev::toUtf8(rval);
            hasExplicitResidency = true;
        }
    }

    if (!forceCopy && !hasExplicitResidency) {
        if (auto sharedCb = lookupSharedComputeBufferForTensor(*t)) {
            if (auto wrapped = wrapEngineComputeBuffer(std::move(sharedCb))) {
                return brokernel::api::bufferValue(std::move(wrapped));
            }
        }
    }
    // A CPU tensor's own memory serves only where kernels run on the CPU: it
    // has no device address, so a GPU dispatch refuses it ("host-only"); with
    // a GPU it is staged into a shared buffer like any other copy.
    ev::Persistent kernelObj(getKernelRoot("bro.kernel.fromTensor"));
    const bool kernelsOnGpu = ev::toBool(ev::getProperty(kernelObj.get(), "gpu"));
    const bool canZeroCopy = (view.is_vulkan() && view.device_address != 0) ||
                             (!kernelsOnGpu && !view.is_gpu() && view.host_ptr != nullptr);
    if (!forceCopy && !hasExplicitResidency && canZeroCopy) {
        auto tkb = std::make_shared<TensorKernelBuffer>(args[0], t, view);
        return brokernel::api::bufferValue(std::move(tkb));
    }

    const size_t nbytes = t->bytes();

    if (!hasExplicitResidency) {
        residency = kernelsOnGpu ? "shared" : "host";
    }

    ev::Persistent createFn(ev::getProperty(kernelObj.get(), "createBuffer"));
    if (!ev::isFunction(createFn.get())) {
        return ev::throwError("bro.kernel.fromTensor: bro.kernel.createBuffer unavailable");
    }

    ev::ObjectBuilder optBuilder;
    optBuilder.set("residency", residency);
    ev::Persistent optObj(optBuilder.get());
    const Value callArgs[2] = {ev::fromDouble(static_cast<double>(nbytes)), optObj.get()};
    const ev::CallResult cr = ev::call(createFn.get(), kernelObj.get(), callArgs);
    if (cr.thrown) return ev::throwValue(cr.value);

    ev::Persistent bufHold(cr.value);
    if (nbytes > 0) {
        auto kb = brokernel::api::bufferOf(bufHold.get());
        std::string err;
        uint64_t dstOff = 0;
        if (auto cb = computeBufferWithOffset(kb, dstOff)) {
            if (!copyTensorToComputeBuffer(engineVulkanContext(), *t, *cb, static_cast<size_t>(dstOff), nbytes, &err)) {
                return ev::throwError("bro.kernel.fromTensor: " + (err.empty() ? "GPU copy failed" : err));
            }
        } else {
            std::vector<uint8_t> staging(nbytes);
            if (!brotensor::interop::copy_bytes_from_tensor(*t, staging.data(), nbytes, &err)) {
                return ev::throwError("bro.kernel.fromTensor: " + err);
            }
            if (!kb || !kb->write(0, staging.data(), nbytes, &err)) {
                return ev::throwError("bro.kernel.fromTensor: " + (err.empty() ? "write failed" : err));
            }
        }
    }
    return bufHold.get();
}

Value js_kernelToTensor(Value, std::span<const Value> args) {
    if (args.size() < 2) return ev::throwTypeError("bro.kernel.toTensor: expects (buffer, shape, options?)");
    auto kb = requireKernelBuffer(args[0], "bro.kernel.toTensor");

    int rows = 1;
    int cols = 1;
    if (args[1].isNumber()) {
        rows = static_cast<int>(args[1].asNumber());
        if (rows < 0) return ev::throwRangeError("bro.kernel.toTensor: shape dimensions must be non-negative");
    } else if (ev::isObject(args[1])) {
        ev::Persistent arr(args[1]);
        Value lenV = ev::getProperty(arr.get(), "length");
        if (!lenV.isNumber()) return ev::throwTypeError("bro.kernel.toTensor: shape must be number or array");
        const double rawLen = lenV.asNumber();
        if (!std::isfinite(rawLen) || rawLen <= 0.0 || rawLen > 32.0)
            return ev::throwRangeError("bro.kernel.toTensor: shape rank must be in 1..32");
        const uint32_t nd = static_cast<uint32_t>(rawLen);
        std::vector<int> dims(nd);
        for (uint32_t i = 0; i < nd; ++i) {
            const double dv = ev::toDouble(ev::getElement(arr.get(), i));
            if (!std::isfinite(dv) || dv < 0.0 || dv > static_cast<double>(std::numeric_limits<int>::max()))
                return ev::throwRangeError("bro.kernel.toTensor: invalid shape dimension");
            dims[i] = static_cast<int>(dv);
        }
        if (nd == 1) {
            rows = dims[0];
            cols = 1;
        } else {
            int64_t lead = 1;
            for (uint32_t i = 0; i + 1 < nd; ++i) {
                if (dims[i] > 0 && lead > std::numeric_limits<int>::max() / dims[i])
                    return ev::throwRangeError("bro.kernel.toTensor: shape dimension overflow");
                lead *= dims[i];
            }
            rows = static_cast<int>(lead);
            cols = dims[nd - 1];
        }
    } else {
        return ev::throwTypeError("bro.kernel.toTensor: invalid shape");
    }

    brotensor::Dtype dt = brotensor::Dtype::FP32;
    brotensor::Device dev = brotensor::default_device();
    if (args.size() >= 3 && ev::isObject(args[2])) {
        ev::Persistent opts(args[2]);
        Value dVal = ev::getProperty(opts.get(), "dtype");
        if (ev::isString(dVal) && !parseTensorDtype(ev::toUtf8(dVal), dt)) {
            return ev::throwTypeError("bro.kernel.toTensor: unsupported dtype '" + ev::toUtf8(dVal) + "'");
        }
        Value devVal = ev::getProperty(opts.get(), "device");
        if (ev::isString(devVal) && !parseTensorDevice(ev::toUtf8(devVal), dev)) {
            return ev::throwTypeError("bro.kernel.toTensor: unsupported device '" + ev::toUtf8(devVal) + "'");
        }
    }

    const size_t numel = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    const size_t elemBytes = static_cast<size_t>(brotensor::dtype_size_bytes(dt));
    const size_t needBytes = numel * elemBytes;
    if (kb->bytes() < needBytes) {
        return ev::throwRangeError("bro.kernel.toTensor: KernelBuffer (" + std::to_string(kb->bytes()) +
                                   " B) is smaller than requested tensor (" + std::to_string(needBytes) + " B)");
    }

    try {
        ensureTensorApi();
        if (needBytes == 0) {
            return brotensor::api::createGpuTensorValue(brotensor::Tensor::empty_on(dev, rows, cols, dt));
        }
        std::string err;
        uint64_t srcOff = 0;
        if (auto cb = computeBufferWithOffset(kb, srcOff)) {
            brotensor::Tensor t = brotensor::Tensor::empty_on(dev, rows, cols, dt);
            if (!copyComputeBufferToTensor(engineVulkanContext(), *cb, static_cast<size_t>(srcOff), t, needBytes, &err)) {
                return ev::throwError("bro.kernel.toTensor: " + err);
            }
            return brotensor::api::createGpuTensorValue(std::move(t));
        }
        std::vector<uint8_t> raw(needBytes);
        if (!kb->read(0, raw.data(), needBytes, &err)) {
            return ev::throwError("bro.kernel.toTensor: " + err);
        }
        brotensor::Tensor t = brotensor::Tensor::from_raw_bytes_on(dev, raw.data(), rows, cols, dt, needBytes);
        return brotensor::api::createGpuTensorValue(std::move(t));
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("bro.kernel.toTensor: ") + ex.what());
    }
}

Value js_kernelCopyToTensor(Value, std::span<const Value> args) {
    if (args.size() < 2) return ev::throwTypeError("bro.kernel.copyToTensor: expects (buffer, tensor)");
    auto kb = requireKernelBuffer(args[0], "bro.kernel.copyToTensor");
    brotensor::Tensor* t = requireTensor(args[1], "bro.kernel.copyToTensor");
    const size_t nbytes = t->bytes();
    if (kb->bytes() < nbytes) {
        return ev::throwRangeError("bro.kernel.copyToTensor: KernelBuffer is smaller than tensor");
    }
    if (nbytes > 0 && !sameTensorBacking(*kb, *t)) {
        std::string err;
        uint64_t srcOff = 0;
        if (auto cb = computeBufferWithOffset(kb, srcOff)) {
            if (!copyComputeBufferToTensor(engineVulkanContext(), *cb, static_cast<size_t>(srcOff), *t, nbytes, &err)) {
                return ev::throwError("bro.kernel.copyToTensor: " + err);
            }
        } else {
            std::vector<uint8_t> staging(nbytes);
            if (!kb->read(0, staging.data(), nbytes, &err)) {
                return ev::throwError("bro.kernel.copyToTensor: " + err);
            }
            if (!brotensor::interop::copy_bytes_to_tensor(staging.data(), nbytes, *t, &err)) {
                return ev::throwError("bro.kernel.copyToTensor: " + err);
            }
        }
    }
    return args[1];
}

Value js_kernelCopyFromTensor(Value, std::span<const Value> args) {
    if (args.size() < 2) return ev::throwTypeError("bro.kernel.copyFromTensor: expects (tensor, buffer)");
    brotensor::Tensor* t = requireTensor(args[0], "bro.kernel.copyFromTensor");
    auto kb = requireKernelBuffer(args[1], "bro.kernel.copyFromTensor");
    const size_t nbytes = t->bytes();
    if (kb->bytes() < nbytes) {
        return ev::throwRangeError("bro.kernel.copyFromTensor: KernelBuffer is smaller than tensor");
    }
    if (nbytes > 0 && !sameTensorBacking(*kb, *t)) {
        std::string err;
        uint64_t dstOff = 0;
        if (auto cb = computeBufferWithOffset(kb, dstOff)) {
            if (!copyTensorToComputeBuffer(engineVulkanContext(), *t, *cb, static_cast<size_t>(dstOff), nbytes, &err)) {
                return ev::throwError("bro.kernel.copyFromTensor: " + err);
            }
        } else {
            std::vector<uint8_t> staging(nbytes);
            if (!brotensor::interop::copy_bytes_from_tensor(*t, staging.data(), nbytes, &err)) {
                return ev::throwError("bro.kernel.copyFromTensor: " + err);
            }
            if (!kb->write(0, staging.data(), nbytes, &err)) {
                return ev::throwError("bro.kernel.copyFromTensor: " + err);
            }
        }
    }
    return args[1];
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

Value js_kernelDispatchTensors(Value, std::span<const Value> args) {
    return dispatchTensorsImpl(args, false, "bro.kernel.dispatchTensors");
}

Value js_kernelDispatchTensorsVerified(Value, std::span<const Value> args) {
    return dispatchTensorsImpl(args, true, "bro.kernel.dispatchTensorsVerified");
}

} // namespace

bool lookupBrotensorVulkanAddress(uint64_t addr, brotensor::Device& outDev) {
    if (addr == 0) return false;
    std::lock_guard<std::mutex> lk(tensorRegMutex());
    for (const auto& [base, e] : tensorRegMap()) {
        if (addr >= base && (addr - base) < e.bytes) {
            outDev = e.device;
            return true;
        }
    }
    return false;
}

bool lookupBrotensorVulkanBuffer(uint64_t addr, BrotensorVkBinding& out) {
    if (addr == 0) return false;
    TensorKernelBuffer* owner = nullptr;
    {
        std::lock_guard<std::mutex> lk(tensorRegMutex());
        for (const auto& [base, e] : tensorRegMap()) {
            if (addr >= base && (addr - base) < e.bytes) {
                out.device = e.device;
                out.baseAddr = base;
                out.bytes = e.bytes;
                owner = e.owners.empty() ? nullptr : e.owners.back();
                break;
            }
        }
    }
    if (!owner) return false;
    out.tensor = owner->tensorPtr();
    if (out.tensor) out.bytes = out.tensor->bytes();
    return out.tensor != nullptr;
}

bool dispatchSpirvOnBrotensor(brotensor::Device vkDev, const brass::target::SpirvKernel& spirv,
                              const brokernel::GpuLaunch& launch, std::string* err) {
    if (spirv.words.empty()) {
        if (err) *err = "kernel '" + spirv.entry + "' has no SPIR-V build";
        return false;
    }
    if (!brotensor::interop::vulkan_spirv_dispatch_available(vkDev)) {
        if (err) *err = "brotensor Vulkan SPIR-V dispatch is unavailable";
        return false;
    }
    std::vector<uint8_t> push;
    if (std::string bad = brass::gpu::pack_push_constants(spirv, launch.args, push); !bad.empty()) {
        if (err) *err = bad;
        return false;
    }

    std::optional<brotensor::Tensor> spilledBuf;
    if (spirv.spilled_params) {
        try {
            spilledBuf.emplace(brotensor::Tensor::empty_on(
                vkDev, 1, static_cast<int>(push.size()), brotensor::Dtype::INT8));
            if (!brotensor::interop::copy_bytes_to_tensor(push.data(), push.size(), *spilledBuf, err)) {
                return false;
            }
            const uint64_t paramAddr = brotensor::interop::view(*spilledBuf).device_address;
            if (paramAddr == 0) {
                if (err) *err = "brotensor spilled parameter buffer has no BDA device address";
                return false;
            }
            push.resize(8);
            std::memcpy(push.data(), &paramAddr, 8);
        } catch (const std::exception& ex) {
            if (err) *err = ex.what();
            return false;
        }
    }

    brotensor::interop::SpirvDispatchDesc desc;
    desc.words = spirv.words.data();
    desc.word_count = spirv.words.size();
    desc.entry_name = spirv.entry.empty() ? "main" : spirv.entry.c_str();
    for (int i = 0; i < 3; ++i) {
        desc.local_size[i] = launch.local_size[i];
        desc.groups[i] = launch.groups[i];
    }
    desc.push_data = push.empty() ? nullptr : push.data();
    desc.push_bytes = static_cast<uint32_t>(push.size());
    desc.local_size_spec_constants = spirv.local_size_spec_constants;
    const bool ok = brotensor::interop::dispatch_spirv(vkDev, desc, err);
    if (ok && spilledBuf.has_value()) {
        brotensor::sync(vkDev);
    }
    return ok;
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

void installKernelTensorInterop() {
    auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    ev::Persistent kernelObj(ev::getProperty(bro.value, "kernel"));
    if (!ev::isObject(kernelObj.get())) return;
    ev::setProperty(kernelObj.get(), "fromTensor", ev::makeFunction(js_kernelFromTensor, 2, "fromTensor"));
    ev::setProperty(kernelObj.get(), "toTensor", ev::makeFunction(js_kernelToTensor, 3, "toTensor"));
    ev::setProperty(kernelObj.get(), "copyToTensor", ev::makeFunction(js_kernelCopyToTensor, 2, "copyToTensor"));
    ev::setProperty(kernelObj.get(), "copyFromTensor", ev::makeFunction(js_kernelCopyFromTensor, 2, "copyFromTensor"));
    ev::setProperty(kernelObj.get(), "dispatchTensors", ev::makeFunction(js_kernelDispatchTensors, 2, "dispatchTensors"));
    ev::setProperty(kernelObj.get(), "dispatchTensorsVerified",
                    ev::makeFunction(js_kernelDispatchTensorsVerified, 2, "dispatchTensorsVerified"));
    installSharedTensorOnKernel();
}

} // namespace bro::bronze_host
