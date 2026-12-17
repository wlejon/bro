// Zero-copy shared GPU/host buffer <-> brotensor GpuTensor allocation,
// registry lookup, and JS bindings (`bro.tensor.createSharedBuffer` / `bro.kernel.createSharedTensor`).

#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_kernel_gpu.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"

#include "embed/embed_object_builder.h"

#include <brokernel/api.h>
#include <brotensor/api.h>
#include <brotensor/kernel_interop.h>
#include <brotensor/runtime.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace ev = bronze::embed;
using Value = bronze::Value;

struct SharedRegEntry {
    std::weak_ptr<render::ComputeBuffer> cb;
};

std::mutex& sharedRegMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<uint64_t, SharedRegEntry>& sharedRegMap() {
    static std::unordered_map<uint64_t, SharedRegEntry> map;
    return map;
}

void registerSharedTensorAddr(uint64_t tensorAddr, const std::shared_ptr<render::ComputeBuffer>& cb) {
    if (tensorAddr == 0 || !cb) return;
    std::lock_guard<std::mutex> lk(sharedRegMutex());
    sharedRegMap()[tensorAddr] = SharedRegEntry{cb};
}

class SharedHostGpuBuffer final : public brokernel::api::GpuBuffer {
public:
    explicit SharedHostGpuBuffer(std::shared_ptr<std::vector<uint8_t>> storage)
        : storage_(std::move(storage)) {}

    uint64_t address() const override { return 0; }
    size_t bytes() const override { return storage_ ? storage_->size() : 0; }
    size_t capacity() const override { return storage_ ? storage_->size() : 0; }
    brokernel::api::BufferResidency residency() const override { return brokernel::api::BufferResidency::Host; }
    void* hostDataForCpu() override { return storage_ && !storage_->empty() ? storage_->data() : nullptr; }
    bool prepareForCpu(std::string*) override { return true; }
    bool write(size_t offset, const void* data, size_t n, std::string* err) override {
        if (!storage_ || offset > storage_->size() || n > storage_->size() - offset) {
            if (err) *err = "SharedHostGpuBuffer write out of bounds";
            return false;
        }
        if (n > 0 && data) std::memcpy(storage_->data() + offset, data, n);
        return true;
    }
    bool read(size_t offset, void* out, size_t n, std::string* err) override {
        if (!storage_ || offset > storage_->size() || n > storage_->size() - offset) {
            if (err) *err = "SharedHostGpuBuffer read out of bounds";
            return false;
        }
        if (n > 0 && out) std::memcpy(out, storage_->data() + offset, n);
        return true;
    }

private:
    std::shared_ptr<std::vector<uint8_t>> storage_;
};

bool parseSharedDtype(const std::string& s, brotensor::Dtype& out) {
    if (s == "f32" || s == "fp32" || s == "float32") { out = brotensor::Dtype::FP32; return true; }
    if (s == "f64" || s == "fp64" || s == "float64") { out = brotensor::Dtype::F64; return true; }
    if (s == "i32" || s == "int32") { out = brotensor::Dtype::INT32; return true; }
    if (s == "i8" || s == "int8" || s == "u8" || s == "uint8") { out = brotensor::Dtype::INT8; return true; }
    if (s == "f16" || s == "fp16" || s == "float16") { out = brotensor::Dtype::FP16; return true; }
    if (s == "bf16" || s == "bfloat16") { out = brotensor::Dtype::BF16; return true; }
    return false;
}

bool parseSharedDevice(const std::string& s, brotensor::Device& out) {
    if (s == "cpu") { out = brotensor::Device::CPU; return true; }
    if (s == "vulkan" || s == "vk") { out = brotensor::Device::vulkan(0); return true; }
    if (s == "cuda") { out = brotensor::Device::cuda(0); return true; }
    if (s == "metal") { out = brotensor::Device::metal(0); return true; }
    if (s == "auto") { out = brotensor::default_device(); return true; }
    return false;
}

Value js_syncToEngine(Value self, std::span<const Value>) {
    Value devV = ev::getProperty(self, "_devType");
    Value idxV = ev::getProperty(self, "_devIdx");
    if (ev::isNumber(devV)) {
        const auto dt = static_cast<brotensor::DeviceType>(static_cast<int>(ev::toDouble(devV)));
        const int idx = ev::isNumber(idxV) ? static_cast<int>(ev::toDouble(idxV)) : 0;
        const brotensor::Device d(dt, idx);
        if (d.is_gpu()) brotensor::sync(d);
    }
    return self;
}

Value js_syncToTensor(Value self, std::span<const Value>) {
    if (auto* comp = engineCompute()) {
        comp->flush();
    }
    if (auto* ctx = engineVulkanContext(); ctx && ctx->isValid()) {
        if (const uint64_t ticket = ctx->queue().lastSubmittedTicket()) {
            ctx->queue().wait(ticket);
        }
    }
    return self;
}

Value js_createSharedImpl(std::span<const Value> args, const char* fnName) {
    if (args.empty() || !ev::isNumber(args[0])) {
        return ev::throwTypeError(std::string(fnName) + ": expects (rows, cols?, options?)");
    }
    const int rows = static_cast<int>(ev::toDouble(args[0]));
    int cols = 1;
    size_t optsIdx = 1;
    if (args.size() >= 2 && ev::isNumber(args[1])) {
        cols = static_cast<int>(ev::toDouble(args[1]));
        optsIdx = 2;
    }
    if (rows <= 0 || cols <= 0) {
        return ev::throwRangeError(std::string(fnName) + ": rows and cols must be positive");
    }

    brotensor::Dtype dt = brotensor::Dtype::FP32;
    brotensor::Device dev = brotensor::default_device();
    if (args.size() > optsIdx && ev::isObject(args[optsIdx])) {
        ev::Persistent opts(args[optsIdx]);
        Value dVal = ev::getProperty(opts.get(), "dtype");
        if (ev::isString(dVal) && !parseSharedDtype(ev::toUtf8(dVal), dt)) {
            return ev::throwTypeError(std::string(fnName) + ": unsupported dtype '" + ev::toUtf8(dVal) + "'");
        }
        Value devVal = ev::getProperty(opts.get(), "device");
        if (ev::isString(devVal) && !parseSharedDevice(ev::toUtf8(devVal), dev)) {
            return ev::throwTypeError(std::string(fnName) + ": unsupported device '" + ev::toUtf8(devVal) + "'");
        }
    }

    SharedTensorAllocation alloc;
    std::string err;
    if (!createZeroCopySharedTensor(rows, cols, dt, dev, alloc, &err)) {
        return ev::throwError(std::string(fnName) + ": " + err);
    }

    ev::Persistent bufHold(alloc.bufferJs);
    ev::Persistent tenHold(alloc.tensorJs);
    ev::ObjectBuilder obj;
    obj.set("buffer", bufHold.get());
    obj.set("tensor", tenHold.get());
    obj.set("rows", ev::fromDouble(rows));
    obj.set("cols", ev::fromDouble(cols));
    obj.set("byteLength", ev::fromDouble(static_cast<double>(alloc.byteLength)));
    obj.set("zeroCopy", ev::fromBool(alloc.zeroCopy));
    if (!alloc.why.empty()) obj.set("why", ev::fromUtf8(alloc.why));
    obj.set("_devType", ev::fromDouble(static_cast<int>(alloc.device.type)));
    obj.set("_devIdx", ev::fromDouble(alloc.device.index));
    obj.def("syncToEngine", 0, js_syncToEngine);
    obj.def("syncToTensor", 0, js_syncToTensor);
    return obj.get();
}

Value js_tensorCreateSharedBuffer(Value, std::span<const Value> args) {
    return js_createSharedImpl(args, "bro.tensor.createSharedBuffer");
}

Value js_kernelCreateSharedTensor(Value, std::span<const Value> args) {
    return js_createSharedImpl(args, "bro.kernel.createSharedTensor");
}

} // namespace

bool createZeroCopySharedTensor(int rows, int cols, brotensor::Dtype dt, brotensor::Device dev,
                                SharedTensorAllocation& out, std::string* err) {
    if (rows <= 0 || cols <= 0) {
        if (err) *err = "rows and cols must be positive";
        return false;
    }
    try {
        ensureTensorApi();
        const size_t nbytes = brotensor::dtype_storage_bytes(dt, static_cast<int64_t>(rows) * cols);
        out.byteLength = nbytes;
        out.device = dev;

        // 1. GPU zero-copy path: exported ComputeBuffer <-> brotensor imported external Tensor::view.
        if (dev.is_gpu()) {
            auto* comp = engineCompute();
            auto* ctx = engineVulkanContext();
            if (!comp || !ctx || !ctx->isValid()) {
                out.why = "the engine has no Vulkan device to share memory with";
            } else if (!ctx->hasExternalMemory()) {
                out.why = "the engine's Vulkan device cannot export memory";
            } else if (!brotensor::interop::can_import_external_buffer(dev, ctx->deviceUUID())) {
                out.why = "the tensor's GPU is not the engine's Vulkan device";
            } else {
                {
                    std::string expErr;
                    auto cb = comp->createExportedBuffer(static_cast<VkDeviceSize>(nbytes), &expErr);
                    if (!cb || !cb->exportedInfo()) out.why = "exporting the engine's buffer failed: " + expErr;
                    if (cb && cb->exportedInfo()) {
                        cb->setExportReleaseHook([](uint64_t id) { brotensor::interop::release_external_buffer(id); });
                        comp->flush();
                        if (const uint64_t ticket = ctx->queue().lastSubmittedTicket()) {
                            ctx->queue().wait(ticket);
                        }
                        const auto* ei = cb->exportedInfo();
                        brotensor::interop::ExternalBufferHandle ext{};
                        ext.id = ei->id;
                        std::memcpy(ext.device_uuid, ei->deviceUuid, 16);
                        ext.size_bytes = static_cast<size_t>(ei->allocBytes);
                        ext.fd = ei->fd;
                        ext.win32_handle = ei->win32Handle;

                        brotensor::Tensor view;
                        std::string impErr;
                        if (brotensor::interop::import_external_tensor_view(dev, ext, 0, rows, cols, dt, view, &impErr)) {
                            const auto tv = brotensor::interop::view(view);
                            registerSharedTensorAddr(tv.device_address, cb);
                            out.computeBuffer = cb;
                            out.device = view.device;
                            out.zeroCopy = true;
                            out.why.clear();
                            ev::Persistent tenVal(brotensor::api::createGpuTensorValueWithOwner(std::move(view), cb));
                            ev::Persistent bufVal(brokernel::api::bufferValue(wrapEngineComputeBuffer(cb)));
                            out.tensorJs = tenVal.get();
                            out.bufferJs = bufVal.get();
                            return true;
                        }
                        out.why = "importing the engine's buffer into the tensor failed: " + impErr;
                    }
                }
            }
        }

        // 1b. Metal (unified memory): host pages the engine imports as device
        // memory and Metal wraps in place, one set of bytes for both.
        if (dev.is_metal()) {
            if (auto* comp = engineCompute(); auto* ctx = engineVulkanContext()) {
                if (comp && ctx && ctx->isValid() && ctx->hasExternalMemoryHost() &&
                    brotensor::interop::can_import_external_buffer(dev, ctx->deviceUUID())) {
                    std::string impErr;
                    if (auto cb = comp->createHostImportedBuffer(static_cast<VkDeviceSize>(nbytes), &impErr)) {
                        cb->setExportReleaseHook([](uint64_t id) { brotensor::interop::release_external_buffer(id); });
                        const auto* ei = cb->exportedInfo();
                        brotensor::interop::ExternalBufferHandle ext{};
                        ext.id = ei->id;
                        std::memcpy(ext.device_uuid, ei->deviceUuid, 16);
                        ext.size_bytes = ei->hostBytes;
                        ext.host_ptr = ei->hostPtr;
                        brotensor::Tensor view;
                        if (brotensor::interop::import_external_tensor_view(dev, ext, 0, rows, cols, dt, view, &impErr)) {
                            const auto tv = brotensor::interop::view(view);
                            registerSharedTensorAddr(tv.device_address, cb);
                            out.computeBuffer = cb;
                            out.device = view.device;
                            out.zeroCopy = true;
                            out.why.clear();
                            ev::Persistent tenVal(brotensor::api::createGpuTensorValueWithOwner(std::move(view), cb));
                            ev::Persistent bufVal(brokernel::api::bufferValue(wrapEngineComputeBuffer(cb)));
                            out.tensorJs = tenVal.get();
                            out.bufferJs = bufVal.get();
                            return true;
                        }
                    }
                }
            }
        }

        // 2. Host zero-copy: a CPU tensor over an engine ComputeBuffer's
        // host-visible mapping, so the engine binds the bytes the tensor writes.
        if (auto* comp = engineCompute(); auto* ctx = engineVulkanContext()) {
            if (comp && ctx && ctx->isValid() && comp->available()) {
                std::string mapErr;
                if (auto cb = comp->createMappedBuffer(static_cast<VkDeviceSize>(nbytes), &mapErr)) {
                    brotensor::Tensor view =
                        brotensor::Tensor::view(brotensor::Device::CPU, cb->mapped(), rows, cols, dt);
                    registerSharedTensorAddr(reinterpret_cast<uint64_t>(cb->mapped()), cb);
                    out.computeBuffer = cb;
                    out.device = brotensor::Device::CPU;
                    out.zeroCopy = !dev.is_gpu();
                    ev::Persistent tenVal(brotensor::api::createGpuTensorValueWithOwner(std::move(view), cb));
                    ev::Persistent bufVal(brokernel::api::bufferValue(wrapEngineComputeBuffer(cb)));
                    out.tensorJs = tenVal.get();
                    out.bufferJs = bufVal.get();
                    return true;
                }
            }
        }

        // 3. No engine GPU: host memory both sides read.
        auto hostMem = std::make_shared<std::vector<uint8_t>>(std::max<size_t>(nbytes, 16), 0);
        brotensor::Tensor view = brotensor::Tensor::view(brotensor::Device::CPU, hostMem->data(), rows, cols, dt);
        auto kb = std::make_shared<SharedHostGpuBuffer>(hostMem);
        out.computeBuffer.reset();
        out.device = brotensor::Device::CPU;
        out.zeroCopy = !dev.is_gpu();
        ev::Persistent tenVal(brotensor::api::createGpuTensorValueWithOwner(std::move(view), hostMem));
        ev::Persistent bufVal(brokernel::api::bufferValue(std::move(kb)));
        out.tensorJs = tenVal.get();
        out.bufferJs = bufVal.get();
        return true;
    } catch (const std::exception& ex) {
        if (err) *err = ex.what();
        return false;
    }
}

std::shared_ptr<render::ComputeBuffer> lookupSharedComputeBufferForTensor(const brotensor::Tensor& t) {
    const auto tv = brotensor::interop::view(t);
    const uint64_t key = tv.is_gpu() ? tv.device_address : reinterpret_cast<uint64_t>(tv.host_ptr);
    if (key == 0) return nullptr;
    std::lock_guard<std::mutex> lk(sharedRegMutex());
    auto& m = sharedRegMap();
    auto it = m.find(key);
    if (it == m.end()) return nullptr;
    auto sp = it->second.cb.lock();
    if (!sp) {
        m.erase(it);
        return nullptr;
    }
    return sp;
}

void installSharedTensorOnTensor() {
    const auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    ev::Persistent tensorObj(ev::getProperty(bro.value, "tensor"));
    if (!ev::isObject(tensorObj.get())) return;
    ev::setProperty(tensorObj.get(), "createSharedBuffer",
                    ev::makeFunction(js_tensorCreateSharedBuffer, 3, "createSharedBuffer"));
}

void installSharedTensorOnKernel() {
    const auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    ev::Persistent kernelObj(ev::getProperty(bro.value, "kernel"));
    if (!ev::isObject(kernelObj.get())) return;
    ev::setProperty(kernelObj.get(), "createSharedTensor",
                    ev::makeFunction(js_kernelCreateSharedTensor, 3, "createSharedTensor"));
}

} // namespace bro::bronze_host
