#include "bronze_host/host_kernel_gpu.h"

#include "bronze_host/host_rooted.h"
#include "embed/embed_host_class.h"
#include "embed/embed_object_builder.h"
#include "engine/engine.h"
#include "render/vulkan_context.h"
#include "render/vulkan_pipeline_cache.h"
#include "util/page_pump.h"

#include <brass/gpu/vulkan_driver.hpp>
#include <brokernel/api.h>
#include <brokernel/brokernel.h>
#include "bronze_host/host_kernel_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include <brotensor/tensor.h>

#include <cstring>
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

// The engine while it runs: the device, its buffers and programs hold this,
// and the shutdown hook clears it. The context is looked up at each use,
// since realms are installed before the engine's Vulkan context comes up.
struct Program;

struct Device {
    engine::Engine* engine = nullptr;
    // Every program made (page thread): one never dispatched holds its
    // driver objects in its build until the shutdown hook destroys them,
    // while the device still stands (a handle's program is made with the
    // handle, KernelModule.kernel, whether or not it is ever run).
    std::vector<std::weak_ptr<Program>> programs;

    render::VulkanContext* context() const {
        render::VulkanContext* ctx = engine ? engine->vulkanContext() : nullptr;
        return ctx && ctx->isValid() && ctx->compute().available() ? ctx : nullptr;
    }
};

constexpr const char* kDeviceLostError =
    "device lost (a submission ran past the GPU watchdog, or GPU memory ran out)";

bool isDeviceLost(render::VulkanContext& ctx) {
    return ctx.queue().isDeviceLost() ||
           (ctx.asyncComputeQueue() && ctx.asyncComputeQueue()->isDeviceLost());
}

bool lost(const Device& d, std::string* err) {
    render::VulkanContext* ctx = d.context();
    if (!ctx) {
        if (err) *err = "no GPU device";
        return true;
    }
    if (isDeviceLost(*ctx)) {
        if (err) *err = kDeviceLostError;
        return true;
    }
    return false;
}

class Readback final : public brokernel::api::GpuReadback {
public:
    explicit Readback(std::shared_ptr<render::ComputeReadback> r) : r_(std::move(r)) {}
    bool ready() const override { return r_->ready(); }
    const void* data() const override { return r_->data(); }
    size_t bytes() const override { return static_cast<size_t>(r_->size()); }

private:
    std::shared_ptr<render::ComputeReadback> r_;
};

class Buffer final : public brokernel::api::GpuBuffer {
public:
    Buffer(std::shared_ptr<Device> device, std::shared_ptr<render::ComputeBuffer> buffer)
        : device_(std::move(device)), buffer_(std::move(buffer)) {}

    uint64_t address() const override { return buffer_->address(); }
    size_t bytes() const override { return static_cast<size_t>(buffer_->size()); }
    size_t capacity() const override { return static_cast<size_t>(buffer_->capacity()); }

    bool write(size_t offset, const void* data, size_t n, std::string* err) override {
        if (lost(*device_, err)) return false;
        util::ScriptGpuWait scriptWait;  // (a script's call: its waits may draw the splash)
        if (device_->context()->compute().write(*buffer_, offset, data, n)) return true;
        if (err) *err = isDeviceLost(*device_->context()) ? kDeviceLostError : "the GPU buffer write failed";
        return false;
    }
    bool read(size_t offset, void* out, size_t n, std::string* err) override {
        if (lost(*device_, err)) return false;
        util::ScriptGpuWait scriptWait;
        if (device_->context()->compute().read(*buffer_, offset, out, n)) return true;
        if (err) *err = isDeviceLost(*device_->context()) ? kDeviceLostError : "the GPU buffer read failed";
        return false;
    }
    std::shared_ptr<brokernel::api::GpuReadback> readLater(size_t offset, size_t n, std::string* err) override {
        if (lost(*device_, err)) return nullptr;
        auto r = device_->context()->compute().readLater(*buffer_, offset, n);
        if (r) return std::make_shared<Readback>(std::move(r));
        if (err) *err = isDeviceLost(*device_->context()) ? kDeviceLostError : "the GPU buffer read failed";
        return nullptr;
    }
    void destroy() override {
        destroyed_ = true;
        if (buffer_) buffer_->releaseDeferred();
    }
    bool isDestroyed() const override { return destroyed_; }

private:
    std::shared_ptr<Device> device_;
    std::shared_ptr<render::ComputeBuffer> buffer_;
    bool destroyed_ = false;

public:
    const std::shared_ptr<render::ComputeBuffer>& computeBuffer() const { return buffer_; }
};

// `bytes` of a Buffer from byte `offset`: a store bounded to that range.
class View final : public brokernel::api::GpuBuffer {
public:
    View(std::shared_ptr<Buffer> buffer, size_t offset, size_t bytes)
        : buffer_(std::move(buffer)), offset_(offset), bytes_(bytes) {}

    uint64_t address() const override { return buffer_->address() + offset_; }
    size_t bytes() const override { return bytes_; }
    size_t capacity() const override { return bytes_; }
    bool write(size_t offset, const void* data, size_t n, std::string* err) override {
        return buffer_->write(offset_ + offset, data, n, err);
    }
    bool read(size_t offset, void* out, size_t n, std::string* err) override {
        return buffer_->read(offset_ + offset, out, n, err);
    }
    std::shared_ptr<brokernel::api::GpuReadback> readLater(size_t offset, size_t n, std::string* err) override {
        return buffer_->readLater(offset_ + offset, n, err);
    }
    bool isDestroyed() const override { return buffer_->isDestroyed(); }

    const std::shared_ptr<render::ComputeBuffer>& computeBuffer() const { return buffer_->computeBuffer(); }
    size_t byteOffset() const { return offset_; }

private:
    std::shared_ptr<Buffer> buffer_;
    size_t offset_;
    size_t bytes_;
};

// A kernel's pipeline, its driver objects built on a thread of their own from
// when the program is made (the driver's compile is not the frame's), which
// touches nothing else; the first dispatch takes them, waiting only if they
// are not in by then, and adopts them on the page thread.
struct Program final : brokernel::api::GpuProgram {
    std::shared_ptr<Device> device;
    std::vector<uint32_t> spirv;   // what the build reads
    std::future<render::ComputePipelineBuild> build;
    std::shared_ptr<render::ComputePipeline> pipeline;
    std::string error;

    std::vector<brokernel::api::ExecutableStats> executableStats() override {
        std::vector<brokernel::api::ExecutableStats> out;
        if (!device) return out;
        render::VulkanContext* ctx = device->context();
        if (!ctx) return out;
        if (build.valid()) pipeline = ctx->compute().adoptPipeline(build.get(), &error);
        if (!pipeline || pipeline->pipeline() == VK_NULL_HANDLE) return out;
        const auto vkStats = render::queryPipelineExecutableStats(ctx->device(), pipeline->pipeline());
        out.reserve(vkStats.size());
        for (const auto& exe : vkStats) {
            brokernel::api::ExecutableStats es;
            es.name = exe.name;
            es.description = exe.description;
            es.subgroupSize = exe.subgroupSize;
            es.statistics.reserve(exe.statistics.size());
            for (const auto& s : exe.statistics) {
                es.statistics.push_back({s.name, s.value});
            }
            out.push_back(std::move(es));
        }
        return out;
    }
};

// What the device can run, in brass's terms: a kernel's SPIR-V capabilities
// are checked against it (VulkanDeviceCaps::missing_for).
brass::gpu::VulkanDeviceCaps capsOf(const render::VulkanContext& ctx) {
    const render::VulkanComputeFeatures& f = ctx.computeFeatures();
    const VkPhysicalDeviceLimits& limits = ctx.deviceProperties().limits;
    brass::gpu::VulkanDeviceCaps caps;
    caps.info.name = ctx.deviceProperties().deviceName;
    caps.buffer_device_address = f.bufferDeviceAddress;
    caps.shader_int64 = f.shaderInt64;
    caps.shader_int16 = f.shaderInt16;
    caps.storage_buffer_8bit = f.storageBuffer8Bit;
    caps.storage_buffer_16bit = f.storageBuffer16Bit;
    caps.subgroup_basic = f.subgroupBasic;
    caps.subgroup_shuffle = f.subgroupShuffle;
    caps.buffer_float32_atomic_add = f.bufferFloat32AtomicAdd;
    caps.shared_float32_atomic_add = f.sharedFloat32AtomicAdd;
    caps.buffer_int64_atomics = f.bufferInt64Atomics;
    caps.shared_int64_atomics = f.sharedInt64Atomics;
    caps.subgroup_size = f.subgroupSize;
    caps.max_push_constant_bytes = limits.maxPushConstantsSize;
    caps.max_shared_bytes = limits.maxComputeSharedMemorySize;
    caps.max_workgroup_invocations = limits.maxComputeWorkGroupInvocations;
    for (int i = 0; i < 3; ++i) caps.max_workgroup_size[i] = limits.maxComputeWorkGroupSize[i];
    return caps;
}

// The buffer ranges a launch of `kernel` reads and writes, so its dispatch
// waits only for the earlier work it conflicts with (render::ComputeAccess):
// each store's address and element count, read or written as declared, and
// the returns' store, written. False where that is not all it can touch (a
// resource bound by descriptor, or arguments not laid out as expected): the
// dispatch is then ordered against everything.
bool launchAccesses(const brokernel::CompiledKernel& kernel, const brokernel::GpuLaunch& launch,
                    std::vector<render::ComputeAccess>& out) {
    out.clear();
    const auto& args = launch.args;
    const auto addressAt = [&](uint32_t i, uint64_t& address) {
        if (i >= args.size() || args[i].kind() != brass::gpu::VulkanArg::Kind::U64 || args[i].bits() == 0) return false;
        address = args[i].bits();
        return true;
    };
    for (const brokernel::KernelParamInfo& p : kernel.params) {
        switch (p.role) {
            case brokernel::ParamRole::Store:
            case brokernel::ParamRole::Stencil: {
                uint64_t address = 0;
                if (p.mir_param_count != 2 || p.mir_param_index + 1 >= args.size() ||
                    !addressAt(p.mir_param_index, address)) {
                    return false;
                }
                const uint64_t count = args[p.mir_param_index + 1].bits();
                out.push_back({address, count * p.element_bytes, p.access != brokernel::AccessMode::Read});
                break;
            }
            case brokernel::ParamRole::Image:
            case brokernel::ParamRole::Sampler:
            case brokernel::ParamRole::Uniform:
            case brokernel::ParamRole::Buffer:
                return false;
            default:
                break;
        }
    }
    if (!kernel.return_type.is_void()) {
        // The last argument: one value a cell of the grid, at most the
        // threads launched.
        uint64_t address = 0;
        if (args.empty() || !addressAt(static_cast<uint32_t>(args.size() - 1), address)) return false;
        uint64_t threads = 1;
        for (int i = 0; i < 3; ++i) threads *= uint64_t{launch.groups[i]} * launch.local_size[i];
        out.push_back({address, threads * std::max<uint64_t>(kernel.return_byte_size, 4), true});
    }
    if (kernel.telemetry_slots > 0 && kernel.uses_telemetry && launch.telemetry_arg_index < args.size()) {
        uint64_t taddr = 0;
        if (addressAt(static_cast<uint32_t>(launch.telemetry_arg_index), taddr)) {
            out.push_back({taddr, uint64_t{kernel.telemetry_slots} * 4, true});
        }
    }
    return kernel.block_bindings.empty();
}

class KernelGpu final : public brokernel::api::GpuDevice {
public:
    explicit KernelGpu(std::shared_ptr<Device> device) : device_(std::move(device)) {}
    ~KernelGpu() override { clearScratchPool(); }

    bool available() const override { return device_->context() != nullptr; }

    std::shared_ptr<brokernel::api::GpuBuffer> createBuffer(size_t bytes, std::string* err) override {
        if (lost(*device_, err)) return nullptr;
        auto buffer = device_->context()->compute().createBuffer(bytes, err);
        if (!buffer) return nullptr;
        return std::make_shared<Buffer>(device_, std::move(buffer));
    }

    void beginBatch() override { ++batchDepth_; }

    bool endBatch(std::string* err) override {
        if (batchDepth_ > 0) --batchDepth_;
        if (lost(*device_, err)) return false;
        util::ScriptGpuWait scriptWait;
        if (batchDepth_ == 0) {
            device_->context()->compute().flush();
        }
        return true;
    }

    std::shared_ptr<brokernel::api::GpuBuffer> acquireScratchBuffer(size_t bytes, std::string* err) override {
        if (lost(*device_, err)) return nullptr;
        const size_t bucket = scratchBucketFor(bytes);
        auto it = scratchPool_.find(bucket);
        if (it != scratchPool_.end() && !it->second.empty()) {
            auto cb = std::move(it->second.back());
            it->second.pop_back();
            scratchPoolBytes_ = scratchPoolBytes_ >= bucket ? (scratchPoolBytes_ - bucket) : 0;
            return std::make_shared<Buffer>(device_, std::move(cb));
        }
        return createBuffer(bucket, err);
    }

    void releaseScratchBuffer(std::shared_ptr<brokernel::api::GpuBuffer> buf) override {
        auto* own = dynamic_cast<Buffer*>(buf.get());
        if (!own || !own->computeBuffer() || !device_->context()) return;
        const size_t bucket = scratchBucketFor(static_cast<size_t>(own->computeBuffer()->size()));
        auto& list = scratchPool_[bucket];
        if (list.size() >= kMaxScratchPerBucket || scratchPoolBytes_ + bucket > kMaxScratchPoolBytes) return;
        list.push_back(own->computeBuffer());
        scratchPoolBytes_ += bucket;
    }

    void reclaim() override {
        if (scratchPoolBytes_ > (kMaxScratchPoolBytes / 2) || !device_->context()) {
            clearScratchPool();
        }
        if (render::VulkanContext* ctx = device_->context()) ctx->compute().reclaim();
    }

    std::shared_ptr<brokernel::api::GpuProgram> createProgram(const brokernel::CompiledKernel& kernel,
                                                              std::string* err) override {
        if (lost(*device_, err)) return nullptr;
        bool hasDescriptorBinding = !kernel.block_bindings.empty();
        if (!hasDescriptorBinding) {
            for (const auto& p : kernel.params) {
                if (brokernel::is_bound_param(p.role) &&
                    p.role != brokernel::ParamRole::Grid &&
                    p.role != brokernel::ParamRole::Shared) {
                    hasDescriptorBinding = true;
                    break;
                }
            }
        }
        if (hasDescriptorBinding) {
            if (err) {
                *err = "kernel '" + kernel.name +
                       "' declares @binding(...) descriptor resources, which are bound by scene.shaders "
                       "material hooks rather than bro.kernel GPU compute dispatches (use store/stencil parameters)";
            }
            return nullptr;
        }
        render::VulkanContext& ctx = *device_->context();
        const brass::target::SpirvKernel& spirv = kernel.spirv;
        if (std::string missing = capsOf(ctx).missing_for(spirv); !missing.empty()) {
            if (err) *err = "kernel '" + kernel.name + "' cannot run on " + ctx.deviceProperties().deviceName + ":\n" + missing;
            return nullptr;
        }
        auto program = std::make_shared<Program>();
        program->device = device_;
        program->spirv = spirv.words;
        render::ComputePipelineDesc desc;
        desc.spirv = program->spirv;
        desc.entry = spirv.entry;
        desc.pushConstantBytes = spirv.push_constant_bytes;
        for (int i = 0; i < 3; ++i) desc.localSize[i] = kernel.local_size[i] ? kernel.local_size[i] : 1;
        desc.localSizeSpecConstants = spirv.local_size_spec_constants;
        desc.label = kernel.name;
        const render::VulkanCompute* compute = &ctx.compute();
        program->build = std::async(std::launch::async, [compute, desc = std::move(desc)] {
            return compute->buildPipeline(desc);
        });
        std::erase_if(device_->programs, [](const std::weak_ptr<Program>& p) { return p.expired(); });
        device_->programs.push_back(program);
        return program;
    }

    bool dispatch(brokernel::api::GpuProgram& program, const brokernel::CompiledKernel& kernel,
                  const brokernel::GpuLaunch& launch, std::string* err) override {
        return run(program, kernel, launch, nullptr, 0, err);
    }

    bool dispatchCounted(brokernel::api::GpuProgram& program, const brokernel::CompiledKernel& kernel,
                         const brokernel::GpuLaunch& launch, brokernel::api::GpuBuffer& counts, size_t offset,
                         std::string* err) override {
        auto* buffer = dynamic_cast<Buffer*>(&counts);
        if (!buffer || !buffer->computeBuffer()) {
            if (err) *err = "the counts are a KernelBuffer of this device";
            return false;
        }
        return run(program, kernel, launch, buffer->computeBuffer().get(), offset, err);
    }

    std::shared_ptr<brokernel::api::GpuCompiledGraph> compileGraph(
        std::span<const brokernel::api::GpuGraphStep> steps, std::string* err) override {
        if (lost(*device_, err)) return nullptr;

        struct PreStep {
            brokernel::api::GpuGraphStep::Kind kind = brokernel::api::GpuGraphStep::Kind::Dispatch;
            std::shared_ptr<Program> program;
            std::shared_ptr<const brokernel::CompiledKernel> kernel;
            // The recorded launch, shared with the KernelGraph: a scalar it
            // sets lands in launch->args, and invalidateStep repacks.
            std::shared_ptr<brokernel::GpuLaunch> launch;
            std::vector<uint8_t> pushBlock;
            bool dirtyPush = false;
            std::vector<render::ComputeAccess> accesses;
            bool accessKnown = false;
            std::shared_ptr<render::ComputeBuffer> buf;
            size_t byteOffset = 0;
            std::vector<uint8_t> writeBytes;
        };

        std::vector<PreStep> compiled;
        compiled.reserve(steps.size());
        for (const auto& s : steps) {
            PreStep ps;
            ps.kind = s.kind;
            if (s.kind == brokernel::api::GpuGraphStep::Kind::Write) {
                uint64_t off = s.byteOffset;
                // (A 'shared' buffer's write goes to its device buffer here;
                // the KernelGraph gives its host copy the same bytes.)
                const auto device = s.targetBuffer ? s.targetBuffer->deviceBuffer() : nullptr;
                auto cb = computeBufferWithOffset(device ? device : s.targetBuffer, off);
                if (!cb) return nullptr;
                ps.buf = std::move(cb);
                ps.byteOffset = static_cast<size_t>(off);
                ps.writeBytes = s.writeBytes;
                compiled.push_back(std::move(ps));
                continue;
            }
            if (!s.program || !s.kernel || !s.launch) return nullptr;
            if (s.kernel->spirv.spilled_params) return nullptr;
            // Fall back if any store argument points to a zero-copy bro.tensor Vulkan device.
            for (const brokernel::KernelParamInfo& kp : s.kernel->params) {
                if (kp.role != brokernel::ParamRole::Store && kp.role != brokernel::ParamRole::Stencil) continue;
                if (kp.mir_param_index >= s.launch->args.size()) continue;
                const auto& a = s.launch->args[kp.mir_param_index];
                if (a.kind() == brass::gpu::VulkanArg::Kind::U64 && a.bits() != 0) {
                    brotensor::Device td;
                    if (lookupBrotensorVulkanAddress(a.bits(), td)) return nullptr;
                }
            }
            auto prog = std::dynamic_pointer_cast<Program>(s.program);
            if (!prog) return nullptr;
            ps.program = std::move(prog);
            ps.kernel = s.kernel;
            ps.launch = s.launch;
            if (std::string bad = brass::gpu::pack_push_constants(ps.kernel->spirv, ps.launch->args, ps.pushBlock); !bad.empty()) {
                if (err) *err = bad;
                return nullptr;
            }
            ps.accessKnown = launchAccesses(*ps.kernel, *s.launch, ps.accesses);
            if (s.kind == brokernel::api::GpuGraphStep::Kind::DispatchCounted) {
                uint64_t off = s.byteOffset;
                const auto device = s.targetBuffer ? s.targetBuffer->deviceBuffer() : nullptr;
                auto cb = computeBufferWithOffset(device ? device : s.targetBuffer, off);
                if (!cb) return nullptr;
                ps.buf = std::move(cb);
                ps.byteOffset = static_cast<size_t>(off);
                if (ps.accessKnown) {
                    ps.accesses.push_back(render::ComputeAccess{ps.buf->address() + ps.byteOffset, 12, false});
                }
            }
            compiled.push_back(std::move(ps));
        }

        class VulkanCompiledGraph final : public brokernel::api::GpuCompiledGraph {
        public:
            VulkanCompiledGraph(KernelGpu* gpu, std::shared_ptr<Device> dev, std::vector<PreStep> st)
                : gpu_(gpu), device_(std::move(dev)), steps_(std::move(st)) {}

            void invalidateStep(uint32_t stepIndex) override {
                if (stepIndex < steps_.size()) steps_[stepIndex].dirtyPush = true;
            }

            bool execute(bool flushBatch, std::string* err) override {
                if (lost(*device_, err)) return false;
                util::ScriptGpuWait scriptWait;
                for (auto& ps : steps_) {
                    if (ps.kind == brokernel::api::GpuGraphStep::Kind::Write) continue;
                    Program& p = *ps.program;
                    if (p.build.valid()) {
                        auto buildFut = std::move(p.build);
                        auto built = util::waitPumping(buildFut, util::PumpReason::GpuWait);
                        if (lost(*device_, err)) return false;
                        p.pipeline = device_->context()->compute().adoptPipeline(std::move(built), &p.error);
                    }
                    if (!p.pipeline) {
                        if (err) *err = p.error;
                        return false;
                    }
                    if (ps.dirtyPush) {
                        if (std::string bad = brass::gpu::pack_push_constants(ps.kernel->spirv, ps.launch->args, ps.pushBlock);
                            !bad.empty()) {
                            if (err) *err = bad;
                            return false;
                        }
                        ps.dirtyPush = false;
                    }
                }

                render::VulkanCompute& compute = device_->context()->compute();
                if (flushBatch) gpu_->beginBatch();
                bool ok = true;
                for (const auto& ps : steps_) {
                    if (ps.kind == brokernel::api::GpuGraphStep::Kind::Write) {
                        if (!compute.write(*ps.buf, ps.byteOffset, ps.writeBytes.data(), ps.writeBytes.size())) {
                            if (err) {
                                *err = isDeviceLost(*device_->context()) ? kDeviceLostError
                                                                         : "the GPU buffer write failed";
                            }
                            ok = false;
                            break;
                        }
                        continue;
                    }
                    const auto access = ps.accessKnown
                                            ? std::span<const render::ComputeAccess>(ps.accesses)
                                            : std::span<const render::ComputeAccess>(render::kAnyAccess);
                    const bool ran = (ps.kind == brokernel::api::GpuGraphStep::Kind::DispatchCounted)
                                         ? compute.dispatchCounted(*ps.program->pipeline, ps.pushBlock, *ps.buf,
                                                                   ps.byteOffset, access)
                                         : compute.dispatch(*ps.program->pipeline, ps.pushBlock, ps.launch->groups, access);
                    if (!ran) {
                        if (err) {
                            *err = isDeviceLost(*device_->context())
                                       ? kDeviceLostError
                                       : ("the GPU dispatch of '" + ps.kernel->name + "' failed");
                        }
                        ok = false;
                        break;
                    }
                }
                if (flushBatch) {
                    std::string endErr;
                    if (!gpu_->endBatch(&endErr) && ok) {
                        ok = false;
                        if (err) *err = std::move(endErr);
                    }
                }
                return ok;
            }

        private:
            KernelGpu* gpu_;
            std::shared_ptr<Device> device_;
            std::vector<PreStep> steps_;
        };

        return std::make_shared<VulkanCompiledGraph>(this, device_, std::move(compiled));
    }

private:
    // One dispatch; `counts` (may be null): where the GPU reads its
    // workgroup counts, at `offset`.
    bool run(brokernel::api::GpuProgram& program, const brokernel::CompiledKernel& kernel,
             const brokernel::GpuLaunch& launch, const render::ComputeBuffer* counts, size_t offset,
             std::string* err) {
        util::ScriptGpuWait scriptWait;
        struct BridgedTensorParam {
            uint64_t baseAddr = 0;
            brotensor::Tensor* tensor = nullptr;
            size_t bytes = 0;
            bool readIn = false;
            bool writeBack = false;
            std::shared_ptr<render::ComputeBuffer> cb;
        };
        std::vector<BridgedTensorParam> bridged;
        brokernel::GpuLaunch patchedLaunch;
        const brokernel::GpuLaunch* activeLaunch = &launch;

        {
            bool sawTensorVk = false;
            bool sawEngineVk = false;
            brotensor::Device tensorDev = brotensor::Device::CPU;
            for (const brokernel::KernelParamInfo& p : kernel.params) {
                if (p.role != brokernel::ParamRole::Store && p.role != brokernel::ParamRole::Stencil) continue;
                if (p.mir_param_index >= launch.args.size()) continue;
                const auto& a = launch.args[p.mir_param_index];
                if (a.kind() != brass::gpu::VulkanArg::Kind::U64 || a.bits() == 0) continue;
                brotensor::Device d;
                if (lookupBrotensorVulkanAddress(a.bits(), d)) {
                    if (sawTensorVk && d.index != tensorDev.index) {
                        if (err) *err = "cannot dispatch zero-copy bro.tensor buffers from different Vulkan devices";
                        return false;
                    }
                    sawTensorVk = true;
                    tensorDev = d;
                } else {
                    sawEngineVk = true;
                }
            }
            if (sawTensorVk && !sawEngineVk && !counts) {
                return dispatchSpirvOnBrotensor(tensorDev, kernel.spirv, launch, err);
            }
            if (sawTensorVk) {
                // Mixed bro.tensor Vulkan buffers + bro.kernel engine buffers (or counted dispatch):
                // bridge tensor buffers into the engine VulkanContext via external-memory D2D copy
                // (zero CPU staging) so arbitrary GpuTensors interoperate seamlessly with .bk shaders
                // and canvas.getContext('kernel') output buffers.
                if (lost(*device_, err)) return false;
                render::VulkanContext* ctx = device_->context();
                patchedLaunch = launch;
                auto findOrAdd = [&](const BrotensorVkBinding& bind) -> BridgedTensorParam& {
                    for (auto& bp : bridged) {
                        if (bp.baseAddr == bind.baseAddr) return bp;
                    }
                    bridged.push_back({bind.baseAddr, bind.tensor, bind.bytes, false, false, {}});
                    return bridged.back();
                };
                for (const brokernel::KernelParamInfo& p : kernel.params) {
                    if (p.role != brokernel::ParamRole::Store && p.role != brokernel::ParamRole::Stencil) continue;
                    if (p.mir_param_index >= launch.args.size()) continue;
                    const auto& a = launch.args[p.mir_param_index];
                    if (a.kind() != brass::gpu::VulkanArg::Kind::U64 || a.bits() == 0) continue;
                    BrotensorVkBinding bind;
                    if (!lookupBrotensorVulkanBuffer(a.bits(), bind)) continue;
                    auto& bp = findOrAdd(bind);
                    if (p.access != brokernel::AccessMode::Write) bp.readIn = true;
                    if (p.access != brokernel::AccessMode::Read) bp.writeBack = true;
                }
                for (auto& bp : bridged) {
                    const size_t allocBytes = std::max<size_t>(bp.bytes, 4);
                    bp.cb = ctx->compute().createBuffer(allocBytes, err);
                    if (!bp.cb) {
                        for (auto& prev : bridged) {
                            if (prev.cb) prev.cb->releaseDeferred();
                        }
                        return false;
                    }
                    if (bp.readIn && bp.bytes > 0) {
                        if (!copyTensorToComputeBuffer(ctx, *bp.tensor, *bp.cb, 0, bp.bytes, err)) {
                            for (auto& prev : bridged) {
                                if (prev.cb) prev.cb->releaseDeferred();
                            }
                            return false;
                        }
                    }
                }
                for (const brokernel::KernelParamInfo& p : kernel.params) {
                    if (p.role != brokernel::ParamRole::Store && p.role != brokernel::ParamRole::Stencil) continue;
                    if (p.mir_param_index >= patchedLaunch.args.size()) continue;
                    const auto& a = patchedLaunch.args[p.mir_param_index];
                    if (a.kind() != brass::gpu::VulkanArg::Kind::U64 || a.bits() == 0) continue;
                    for (const auto& bp : bridged) {
                        if (a.bits() >= bp.baseAddr && (a.bits() - bp.baseAddr) < std::max<size_t>(bp.bytes, 4)) {
                            patchedLaunch.args[p.mir_param_index] =
                                brass::gpu::VulkanArg(static_cast<uint64_t>(bp.cb->address() + (a.bits() - bp.baseAddr)));
                            break;
                        }
                    }
                }
                activeLaunch = &patchedLaunch;
            }
        }
        auto releaseBridged = [&]() {
            for (auto& bp : bridged) {
                if (bp.cb) bp.cb->releaseDeferred();
            }
        };
        if (lost(*device_, err)) {
            releaseBridged();
            return false;
        }
        std::vector<uint8_t> block;
        if (std::string bad = brass::gpu::pack_push_constants(kernel.spirv, activeLaunch->args, block); !bad.empty()) {
            if (err) *err = bad;
            releaseBridged();
            return false;
        }
        auto& p = static_cast<Program&>(program);
        if (p.build.valid()) {
            // Move future locally before waitPumping so re-entrant dispatch/stats
            // during pumping cannot call get() on the same future, and re-check
            // device liveness afterward.
            auto buildFut = std::move(p.build);
            auto built = util::waitPumping(buildFut, util::PumpReason::GpuWait);
            if (lost(*device_, err)) {
                releaseBridged();
                return false;
            }
            p.pipeline = device_->context()->compute().adoptPipeline(std::move(built), &p.error);
        }
        render::VulkanCompute& compute = device_->context()->compute();
        if (!p.pipeline) {
            if (err) *err = p.error;
            releaseBridged();
            return false;
        }
        bool known = launchAccesses(kernel, *activeLaunch, access_);
        if (kernel.spirv.spilled_params) {
            uint64_t paramAddr = 0;
            render::ComputeAccess paramRead{};
            if (!compute.uploadSpilledParams(block, paramAddr, paramRead)) {
                if (err) *err = "failed to upload spilled kernel parameters";
                releaseBridged();
                return false;
            }
            if (known) access_.push_back(paramRead);
            block.resize(8);
            std::memcpy(block.data(), &paramAddr, 8);
        }
        if (counts && known) access_.push_back(render::ComputeAccess{counts->address() + offset, 12, false});
        const auto access = known ? std::span<const render::ComputeAccess>(access_)
                                  : std::span<const render::ComputeAccess>(render::kAnyAccess);
        const bool dispatched = counts ? compute.dispatchCounted(*p.pipeline, block, *counts, offset, access)
                                       : compute.dispatch(*p.pipeline, block, activeLaunch->groups, access);
        if (!dispatched) {
            releaseBridged();
            if (err) {
                *err = isDeviceLost(*device_->context()) ? kDeviceLostError
                                                         : ("the GPU dispatch of '" + kernel.name + "' failed");
            }
            return false;
        }
        if (!bridged.empty()) {
            bool anyWriteBack = false;
            for (const auto& bp : bridged) {
                if (bp.writeBack && bp.bytes > 0) anyWriteBack = true;
            }
            if (anyWriteBack) {
                compute.flush();
                render::VulkanContext* ctx = device_->context();
                for (const auto& bp : bridged) {
                    if (bp.writeBack && bp.bytes > 0) {
                        if (!copyComputeBufferToTensor(ctx, *bp.cb, 0, *bp.tensor, bp.bytes, err)) {
                            releaseBridged();
                            return false;
                        }
                    }
                }
            }
            releaseBridged();
        }
        return true;
    }

private:
    static constexpr size_t kMaxScratchPerBucket = 4;
    static constexpr size_t kMaxScratchPoolBytes = 64ull << 20;

    static size_t scratchBucketFor(size_t bytes) {
        if (bytes > (1ull << 30)) return bytes;
        size_t b = 256;
        while (b < bytes) b <<= 1;
        return b;
    }

    void clearScratchPool() {
        scratchPool_.clear();
        scratchPoolBytes_ = 0;
    }

    std::shared_ptr<Device> device_;
    std::vector<render::ComputeAccess> access_;   // a dispatch's, reused
    uint32_t batchDepth_ = 0;
    std::unordered_map<size_t, std::vector<std::shared_ptr<render::ComputeBuffer>>> scratchPool_;
    size_t scratchPoolBytes_ = 0;
};

// One device for every main-thread realm (the page and its iframes).
std::shared_ptr<Device> s_device;

} // namespace

std::shared_ptr<render::ComputeBuffer> computeBufferOf(bronze::Value v) {
    return computeBufferOf(brokernel::api::bufferOf(v));
}

std::shared_ptr<render::ComputeBuffer> computeBufferOf(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer) {
    const auto* own = dynamic_cast<const Buffer*>(buffer.get());
    return own && own->computeBuffer() && own->computeBuffer()->buffer() != VK_NULL_HANDLE ? own->computeBuffer()
                                                                                           : nullptr;
}

std::shared_ptr<render::ComputeBuffer> computeBufferWithOffset(bronze::Value v, uint64_t& ioByteOffset) {
    return computeBufferWithOffset(brokernel::api::bufferOf(v), ioByteOffset);
}

std::shared_ptr<render::ComputeBuffer> computeBufferWithOffset(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer,
                                                               uint64_t& ioByteOffset) {
    if (const auto* own = dynamic_cast<const Buffer*>(buffer.get())) {
        return own->computeBuffer() && own->computeBuffer()->buffer() != VK_NULL_HANDLE ? own->computeBuffer()
                                                                                        : nullptr;
    }
    if (const auto* view = dynamic_cast<const View*>(buffer.get())) {
        if (view->computeBuffer() && view->computeBuffer()->buffer() != VK_NULL_HANDLE) {
            ioByteOffset += static_cast<uint64_t>(view->byteOffset());
            return view->computeBuffer();
        }
    }
    return nullptr;
}

std::shared_ptr<brokernel::api::GpuBuffer> createEngineBuffer(size_t bytes, std::string* err) {
    if (!s_device || lost(*s_device, err)) return nullptr;
    auto buffer = s_device->context()->compute().createBuffer(bytes, err);
    if (!buffer) return nullptr;
    return std::make_shared<Buffer>(s_device, std::move(buffer));
}

std::shared_ptr<brokernel::api::GpuBuffer> wrapEngineComputeBuffer(std::shared_ptr<render::ComputeBuffer> buffer) {
    if (!buffer || !s_device) return nullptr;
    return std::make_shared<Buffer>(s_device, std::move(buffer));
}

std::shared_ptr<brokernel::api::GpuBuffer> engineBufferView(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer,
                                                            size_t offset, size_t bytes) {
    auto own = std::dynamic_pointer_cast<Buffer>(buffer);
    if (!own || offset > own->bytes() || bytes > own->bytes() - offset) return nullptr;
    return std::make_shared<View>(std::move(own), offset, bytes);
}

std::shared_ptr<render::ComputeReadback> engineReadLater(const std::shared_ptr<brokernel::api::GpuBuffer>& buffer,
                                                         size_t offset, size_t bytes) {
    auto own = std::dynamic_pointer_cast<Buffer>(buffer);
    if (!own || !s_device || !s_device->context() || offset > own->bytes() || bytes > own->bytes() - offset)
        return nullptr;
    return s_device->context()->compute().readLater(*own->computeBuffer(), offset, bytes);
}

render::VulkanCompute* engineCompute() {
    return s_device && s_device->context() ? &s_device->context()->compute() : nullptr;
}

render::VulkanContext* engineVulkanContext() {
    return s_device ? s_device->context() : nullptr;
}

namespace {

namespace ev = bronze::embed;

// A bro.kernel.background job: the background ticket its work went in.
struct BackgroundJob {
    uint64_t ticket = 0;
    bool done = false;
};
ev::HostClass g_jobClass;

// done: whether the GPU has finished the job's work; true makes the frames'
// reads of what it wrote wait for it (render::VulkanCompute::
// acquireBackground: a wait already passed costs nothing).
bronze::Value js_jobDone(bronze::Value self, std::span<const bronze::Value>) {
    auto* job = static_cast<BackgroundJob*>(g_jobClass.unwrap(self));
    if (!job) return ev::throwTypeError("BackgroundJob.done: not a BackgroundJob");
    if (!job->done) {
        render::VulkanCompute* compute = engineCompute();
        if (!compute || compute->backgroundComplete(job->ticket)) {
            if (compute) compute->acquireBackground(job->ticket);
            job->done = true;
        }
    }
    return ev::fromBool(job->done);
}

// bro.kernel.background(fnOrGraph, params?): records every dispatch, write and
// buffer creation into the background stream (render::VulkanCompute::
// beginBackground), submitted when it returns; accepts either a JS callback or
// a KernelGraph (zero JS callback overhead).
bronze::Value js_background(bronze::Value, std::span<const bronze::Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.kernel.background: expected a function or KernelGraph");
    const bool isGraph = brokernel::api::isKernelGraph(args[0]);
    if (!isGraph && !ev::isFunction(args[0]))
        return ev::throwTypeError("bro.kernel.background: expected a function or KernelGraph");
    render::VulkanCompute* compute = engineCompute();
    if (!compute) return ev::throwTypeError("bro.kernel.background: no GPU device");
    if (compute->inBackground()) return ev::throwTypeError("bro.kernel.background: already inside a background job");
    compute->beginBackground();
    if (isGraph) {
        std::optional<bronze::Value> params;
        if (args.size() > 1 && !ev::isUndefined(args[1])) params = args[1];
        std::string err;
        const bool ok = brokernel::api::runKernelGraph(args[0], params, /*flushBatch=*/false, &err);
        const uint64_t ticket = compute->endBackground();
        if (!ok) return ev::throwError("bro.kernel.background: " + err);
        auto job = std::make_unique<BackgroundJob>();
        job->ticket = ticket;
        return g_jobClass.createInstance(std::move(job));
    }
    const ev::CallResult r = ev::call(args[0], ev::undefined(), std::span<const bronze::Value>());
    const uint64_t ticket = compute->endBackground();
    if (r.thrown) return ev::throwValue(r.value);
    auto job = std::make_unique<BackgroundJob>();
    job->ticket = ticket;
    return g_jobClass.createInstance(std::move(job));
}

} // namespace

void installKernelBackground() {
    // (Realms install before the engine's device is up: a call without one
    // throws.)
    g_jobClass.install("BackgroundJob", 0, nullptr, [](ev::ObjectBuilder& b) { b.accessor("done", js_jobDone); },
                       /*global=*/false);
    const auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    const Rooted kernel(ev::getProperty(bro.value, "kernel"));
    if (!ev::isObject(kernel)) return;
    const Rooted fn(ev::makeFunction(js_background, 1, "background"));
    ev::setProperty(kernel, "background", fn);
}

void installKernelGpu(engine::Engine& engine) {
    if (s_device && s_device->engine == &engine) return;
    s_device = std::make_shared<Device>();
    s_device->engine = &engine;
    brokernel::api::setGpuDevice(std::make_shared<KernelGpu>(s_device));
    // bro.kernel's compiles on the page thread run on a worker while this
    // thread pumps (util/page_pump.h); compileAsync's promises settle once a
    // frame, headless's all of them in the frame after they were asked for.
    if (util::onPageThread()) {
        brokernel::api::setThreadWaitPump([] { util::pumpPageThread(util::PumpReason::Wait); },
                                          util::kPumpIntervalMs);
    }
    const bool settleAll = engine.displayMode() != engine::DisplayMode::Windowed;
    engine.addFramePump([settleAll] {
        brokernel::api::settleAsyncCompiles(settleAll);
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
    engine.addShutdownHook([] {
        brokernel::api::shutdownKernelAsync();
        brokernel::api::setThreadWaitPump(nullptr, 0);
    });
    engine.addShutdownHook([device = s_device] {
        // A program never dispatched still holds its build: destroyed now,
        // before the device goes. One a dispatch adopted is the compute's
        // own and goes with it.
        for (const std::weak_ptr<Program>& weak : device->programs) {
            if (std::shared_ptr<Program> p = weak.lock(); p && p->build.valid()) {
                render::ComputePipelineBuild unused = p->build.get();
            }
        }
        device->programs.clear();
        shutdownTensorGpuBridge();
        device->engine = nullptr;
        brokernel::api::setGpuDevice(nullptr);
    });
}

} // namespace bro::bronze_host
