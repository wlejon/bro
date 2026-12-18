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
        : jsTensor_(makeDeferredPersistent(jsTensorVal)),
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
        return jsTensor_ ? brotensor::api::getTensorFromHandle(jsTensor_->get()) : nullptr;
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

    std::shared_ptr<ev::Persistent> jsTensor_;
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
    ev::Persistent tensorRoot(args[0]);
    brotensor::Tensor* t = requireTensor(tensorRoot.get(), "bro.kernel.fromTensor");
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
    const bool canZeroCopy = (view.is_vulkan() && view.device_address != 0) ||
                             (!view.is_gpu() && view.host_ptr != nullptr);
    if (!forceCopy && !hasExplicitResidency && canZeroCopy) {
        auto tkb = std::make_shared<TensorKernelBuffer>(tensorRoot.get(), t, view);
        return brokernel::api::bufferValue(std::move(tkb));
    }

    const size_t nbytes = t->bytes();

    ev::Persistent kernelObj(getKernelRoot("bro.kernel.fromTensor"));
    if (!hasExplicitResidency) {
        residency = ev::toBool(ev::getProperty(kernelObj.get(), "gpu")) ? "shared" : "host";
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


} // namespace

bronze::Value js_kernelDispatchTensors(bronze::Value, std::span<const bronze::Value> args);
bronze::Value js_kernelDispatchTensorsVerified(bronze::Value, std::span<const bronze::Value> args);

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
