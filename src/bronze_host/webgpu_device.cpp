// The page's WebGPU devices: requesting one, its create* calls, the errors and
// the loss js/webgpu.js is told of, and the engine's calls every turn.

#include "bronze_host/webgpu_internal.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/webgpu_bindings.h"

#include "engine/engine.h"
#include "engine/gpu_canvases.h"
#include "render/vulkan_context.h"
#include "util/log.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <type_traits>

extern "C" void bro_webgpu_main();

namespace bro::bronze_host {

namespace {

using webgpu::GPUError;
using webgpu::GPUDevice;

struct DeviceEntry {
    std::shared_ptr<GPUDevice> core;
    /// js/webgpu.js's, told ('error', filter, message) and ('lost', reason, message).
    ev::Persistent listener;
    std::vector<GPUError> errors;   // for "uncapturederror", which the next turn dispatches
};

uint64_t nextPageNumber() {
    static uint64_t last = 0;
    return ++last;
}

// One page's: a document's of the app, by its compartment.
struct Page {
    uint64_t number = nextPageNumber();   // no two pages have had the same
    std::vector<std::unique_ptr<DeviceEntry>> devices;
    std::vector<GpuBuffer*> mapped;
    ev::Persistent hooks;
    bool turning = false;
};
using Pages = std::map<uint64_t, std::shared_ptr<Page>>;
Pages& pages() {
    static Pages* const all = new Pages;   // (never freed: the app's hooks outlive its page, as the realm does)
    return *all;
}
Page& page() {
    std::shared_ptr<Page>& p = pages()[currentCompartmentId()];
    if (!p) p = std::make_shared<Page>();
    return *p;
}

// Whether the listener wants the message logged.
bool tell(const ev::Persistent& listener, const char* what, std::string_view kind, const std::string& message) {
    if (!ev::isFunction(listener.get())) return true;
    const Value args[3] = {ev::fromUtf8(what), ev::fromUtf8(kind), ev::fromUtf8(message)};
    const ev::CallResult r = ev::call(listener.get(), ev::undefined(), std::span<const Value>(args, 3));
    if (r.thrown) {
        reportBronzeError("WebGPU", r.value);
        return true;
    }
    return ev::toBool(r.value);
}

// Lost: nothing more comes of it.
void retire(const std::shared_ptr<GPUDevice>& device) {
    std::vector<GpuBuffer*> mapped;
    for (const auto& [id, p] : pages())
        for (GpuBuffer* b : p->mapped)
            if (&b->core->device() == device.get()) mapped.push_back(b);
    for (GpuBuffer* b : mapped) b->detach();
    device->destroy();
    std::unique_ptr<DeviceEntry> entry;
    for (const auto& [id, p] : pages()) {
        const auto it =
            std::find_if(p->devices.begin(), p->devices.end(), [&](const auto& e) { return e->core == device; });
        if (it == p->devices.end()) continue;
        entry = std::move(*it);
        p->devices.erase(it);
        break;
    }
    if (!entry) return;
    device->setUncapturedErrorHandler([](const GPUError&) {});
    tell(entry->listener, "lost", webgpu::nameOf(device->lost()->reason), device->lost()->message);
}

// The running compartment's page's turn.
void turnPage(Page& p) {
    struct Turning {
        bool& on;
        explicit Turning(bool& flag) : on(flag) { on = true; }
        ~Turning() { on = false; }
    };
    std::optional<Turning> turning(std::in_place, p.turning);
    const uint64_t number = p.number;
    std::vector<std::shared_ptr<GPUDevice>> devices;
    for (const auto& e : p.devices) devices.push_back(e->core);
    for (const auto& device : devices) device->tick();
    gpuExpireExternalTextures();
    for (const auto& device : devices) {
        if (number != p.number) break;
        const auto it =
            std::find_if(p.devices.begin(), p.devices.end(), [&](const auto& e) { return e->core == device; });
        if (it == p.devices.end()) continue;
        const std::vector<GPUError> errors = std::move((*it)->errors);
        (*it)->errors.clear();
        const ev::Persistent listener = (*it)->listener;
        for (const GPUError& e : errors)
            if (tell(listener, "error", webgpu::nameOf(e.type), e.message)) LOG_WARN("WebGPU: %s", e.message.c_str());
        if (device->lost()) {
            LOG_WARN("WebGPU: a device is lost: %s", device->lost()->message.c_str());
            retire(device);
        }
    }
    turning.reset();
    if (ev::microtasksPending()) ev::drainMicrotasks();
}

void turn() {
    // What a page is told may end another, or begin one.
    std::vector<std::pair<uint64_t, std::shared_ptr<Page>>> all;
    for (const auto& [id, p] : pages())
        if (!p->turning && !p->devices.empty()) all.emplace_back(id, p);
    for (const auto& [id, p] : all) {
        Compartment* c = compartmentById(id);
        if (!c || c->dying) continue;
        const CompartmentScope scope(c);
        if (scope.entered()) turnPage(*p);
    }
}

bool waiting() {
    for (const auto& [id, p] : pages())
        for (const auto& e : p->devices)
            if (!e->errors.empty() || e->core->waiting()) return true;
    return false;
}

void endPage(uint64_t compartment, Page& p) {
    p.number = nextPageNumber();
    while (!p.mapped.empty()) p.mapped.back()->detach();
    gpuForgetExternalTextures(compartment);
    const std::vector<std::unique_ptr<DeviceEntry>> devices = std::move(p.devices);
    p.devices.clear();
    for (const auto& e : devices) {
        e->core->setUncapturedErrorHandler([](const GPUError&) {});
        e->core->destroy();
    }
}

void endAllPages() {
    const Pages all = pages();
    for (const auto& [id, p] : all) endPage(id, *p);
}

Value textArray(std::span<const std::string_view> names) {
    return hostArrayOf(names.size(), [&](size_t i) { return ev::fromUtf8(names[i]); });
}

Value featureArray(const webgpu::FeatureSet& features) {
    std::vector<std::string_view> names;
    for (const auto& e : webgpu::enumEntries<webgpu::FeatureName>())
        if (features.has(e.value)) names.push_back(e.name);
    return textArray(names);
}

Value limitObject(const webgpu::Limits& limits) {
    ObjectBuilder b;
    for (const webgpu::LimitInfo& info : webgpu::limitInfos())
        b.set(std::string(info.name).c_str(), ev::fromDouble(static_cast<double>(limits.*info.member)));
    return b.get();
}

// {handle, features, limits, info}, or null.
Value requestAdapter(Value, std::span<const Value>) {
    render::VulkanContext* context = engineVulkanContext();
    if (!context) {
        LOG_WARN("WebGPU: there is no GPU here: requestAdapter() answers null");
        return ev::null();
    }
    auto cell = std::make_unique<GpuAdapter>();
    cell->core = webgpu::GPUAdapter::request(*context, gpuShaderFeatures());
    if (!cell->core) {
        LOG_WARN("WebGPU: the GPU is lost, or its driver has no synchronization2: requestAdapter() answers null");
        return ev::null();
    }
    const webgpu::GPUAdapter& adapter = *cell->core;
    const webgpu::AdapterInfo& from = adapter.info();
    ObjectBuilder info;
    info.set("vendor", ev::fromUtf8(from.vendor));
    info.set("architecture", ev::fromUtf8(from.architecture));
    info.set("device", ev::fromUtf8(from.device));
    info.set("description", ev::fromUtf8(from.description));
    info.set("subgroupMinSize", ev::fromDouble(from.subgroupMinSize));
    info.set("subgroupMaxSize", ev::fromDouble(from.subgroupMaxSize));
    info.set("isFallbackAdapter", ev::fromBool(from.isFallbackAdapter));
    ObjectBuilder out;
    out.set("features", featureArray(adapter.features()));
    out.set("limits", limitObject(adapter.limits()));
    out.set("info", info.get());
    out.set("handle", gpuClass<GpuAdapter>().createInstance(std::move(cell), ev::Finalize::Deferred));
    return out.get();
}

// (adapter handle, descriptor, listener) -> {handle, queue, features, limits}
Value requestDevice(Value, std::span<const Value> a) {
    const GpuPath call{"requestDevice"};
    GpuAdapter* adapter = gpuCell<GpuAdapter>(argAt(a, 0));
    if (!adapter) ev::throwTypeError("requestDevice: not a GPUAdapter");
    const GpuDict d(argAt(a, 1), call);
    webgpu::DeviceDescriptor descriptor;
    descriptor.label = d.label();
    if (const Value f = d.get("requiredFeatures"); !ev::isUndefined(f)) {
        const GpuPath at = d.path("requiredFeatures");
        const GpuList list(f, at);
        for (uint32_t i = 0; i < list.size(); ++i)
            descriptor.requiredFeatures.push_back(gpuEnum<webgpu::FeatureName>(list[i], list.path(i)));
    }
    if (const Value l = d.get("requiredLimits"); !ev::isUndefined(l)) {
        const GpuPath at = d.path("requiredLimits");
        for (const std::string& name : gpuKeys(l, at)) {
            const Value v = ev::getProperty(l, name);
            if (ev::isUndefined(v)) continue;
            const GpuPath where{name.c_str(), &at, 0};
            descriptor.requiredLimits.emplace_back(
                name, static_cast<uint64_t>(gpuInteger(v, where, 0, 9007199254740991.0)));
        }
    }
    if (const Value q = d.get("defaultQueue"); !ev::isUndefined(q)) {
        const GpuPath at = d.path("defaultQueue");
        descriptor.queueLabel = GpuDict(q, at).label();
    }
    const webgpu::DeviceRequest made = adapter->core->requestDevice(descriptor);
    if (made.failure == webgpu::DeviceRequest::Failure::TypeError) ev::throwTypeError(made.message);
    if (!made.device) gpuDomError("OperationError", made.message);

    auto entry = std::make_unique<DeviceEntry>();
    entry->core = made.device;
    entry->listener.set(argAt(a, 2));
    made.device->setUncapturedErrorHandler([e = entry.get()](const GPUError& error) {
        // (A page that makes one every draw is told of enough of them.)
        if (e->errors.size() < 256) e->errors.push_back(error);
    });
    page().devices.push_back(std::move(entry));

    ObjectBuilder out;
    out.set("features", featureArray(made.device->features()));
    out.set("limits", limitObject(made.device->limits()));
    out.set("queue", gpuWrap<GpuQueue>(made.device->queue()));
    out.set("handle", gpuWrap<GpuDevice>(made.device));
    return out.get();
}

Value pipelineError(const GPUError& e) {
    const Value args[2] = {ev::fromUtf8(e.message),
                           ev::fromUtf8(e.type == webgpu::ErrorFilter::Validation ? "validation" : "internal")};
    return gpuCallHook("pipelineError", std::span<const Value>(args, 2));
}

template <class Cell>
auto settlePipeline(const ev::Persistent& promise) {
    return [promise, asked = gpuPage()](std::shared_ptr<typename Cell::Core> made, const GPUError& error) {
        if (asked != gpuPage()) return;
        if (made) ev::resolvePromise(promise.get(), gpuWrap<Cell>(std::move(made)));
        else ev::rejectPromise(promise.get(), pipelineError(error));
    };
}

}  // namespace

// ---------------------------------------------------------------- What others use

uint64_t gpuPage() { return page().number; }

void gpuDestroyDevice(const std::shared_ptr<GPUDevice>& device) { retire(device); }

void gpuNoteMapped(GpuBuffer* buffer, bool mapped) {
    // Let go of from anywhere: a collection, or its page's end.
    if (!mapped) {
        for (const auto& [id, p] : pages()) std::erase(p->mapped, buffer);
        return;
    }
    auto& all = page().mapped;
    if (std::find(all.begin(), all.end(), buffer) == all.end()) all.push_back(buffer);
}

Value gpuCallHook(const char* name, std::span<const Value> args) {
    const Value hooks = page().hooks.get();
    if (!ev::isObject(hooks)) return ev::undefined();
    const Value fn = ev::getProperty(hooks, name);
    const ev::CallResult r = ev::call(fn, hooks, args);
    if (r.thrown) ev::throwValue(r.value);
    return r.value;
}

std::shared_ptr<GPUDevice> gpuDeviceOf(Value v, const GpuPath& at) {
    const GpuDevice* cell = gpuCell<GpuDevice>(gpuCallHook("handleOf", std::span<const Value>(&v, 1)));
    if (!cell) gpuTypeError(at, "is not a GPUDevice");
    return cell->core;
}

Value gpuPromise(const std::function<void(const ev::Persistent&)>& begin) {
    const ev::Persistent promise(ev::createPromise());
    const ev::CallResult r = ev::catchThrow([&]() -> Value {
        begin(promise);
        return ev::undefined();
    });
    if (r.thrown) ev::rejectPromise(promise.get(), r.value);
    return promise.get();
}

void GpuMemory::set(uint64_t bytes) {
    const int64_t now = static_cast<int64_t>(std::min<uint64_t>(bytes, uint64_t{1} << 40));
    if (now != bytes_) ev::adjustExternalMemory(now - bytes_);
    bytes_ = now;
}

// ------------------------------------------------------------------- GPUDevice

void GpuDevice::destroy() {
    const std::shared_ptr<GPUDevice> device = core;
    gpuDestroyDevice(device);
}

Value GpuDevice::createBuffer(Value v) {
    const webgpu::BufferDescriptor d = gpuBufferDescriptor(v, {"createBuffer"});
    std::shared_ptr<webgpu::GPUBuffer> made = core->createBuffer(d);
    if (!made)
        ev::throwRangeError(d.size % 4 != 0 ? "createBuffer: with mappedAtCreation, size is a multiple of 4"
                                            : "createBuffer: there is no memory to map " + std::to_string(d.size) +
                                                  " bytes");
    const bool valid = made->valid();
    const Value out = gpuWrap<GpuBuffer>(std::move(made));
    if (valid) gpuCell<GpuBuffer>(out)->memory.set(d.size);
    return out;
}

Value GpuDevice::createTexture(Value v) {
    const webgpu::TextureDescriptor d = gpuTextureDescriptor(v, {"createTexture"}, *core);
    std::shared_ptr<webgpu::GPUTexture> made = core->createTexture(d);
    uint64_t bytes = 0;
    if (made->valid()) {
        const webgpu::FormatInfo& f = webgpu::formatInfo(d.format);
        bytes = uint64_t{d.size.width} * d.size.height * d.size.depthOrArrayLayers * d.sampleCount *
                (f.blockBytes ? uint64_t{f.blockBytes} : uint64_t{4}) / std::max<uint64_t>(uint64_t{f.blockWidth} * f.blockHeight, 1);
        if (d.mipLevelCount > 1) bytes += bytes / 3;
    }
    const Value out = gpuWrap<GpuTexture>(std::move(made));
    gpuCell<GpuTexture>(out)->memory.set(bytes);
    return out;
}

Value GpuDevice::createSampler(Value v) {
    return gpuWrap<GpuSampler>(core->createSampler(gpuSamplerDescriptor(v, {"createSampler"})));
}
Value GpuDevice::createBindGroupLayout(Value v) {
    return gpuWrap<GpuBindGroupLayout>(
        core->createBindGroupLayout(gpuBindGroupLayoutDescriptor(v, {"createBindGroupLayout"}, *core)));
}
Value GpuDevice::createPipelineLayout(Value v) {
    return gpuWrap<GpuPipelineLayout>(
        core->createPipelineLayout(gpuPipelineLayoutDescriptor(v, {"createPipelineLayout"})));
}
Value GpuDevice::createBindGroup(Value v) {
    return gpuWrap<GpuBindGroup>(core->createBindGroup(gpuBindGroupDescriptor(v, {"createBindGroup"})));
}

Value GpuDevice::createShaderModule(Value v) {
    const GpuPath call{"createShaderModule"};
    const GpuDict d(v, call);
    const std::string code = hostDomString(d.need("code"));
    webgpu::ShaderModuleDescriptor made;
    if (!core->lost()) made = gpuCompileShader(code, *core);
    made.label = d.label();
    return gpuWrap<GpuShaderModule>(core->createShaderModule(std::move(made)));
}

Value GpuDevice::createComputePipeline(Value v) {
    return gpuWrap<GpuComputePipeline>(
        core->createComputePipeline(gpuComputePipelineDescriptor(v, {"createComputePipeline"})));
}
Value GpuDevice::createRenderPipeline(Value v) {
    return gpuWrap<GpuRenderPipeline>(
        core->createRenderPipeline(gpuRenderPipelineDescriptor(v, {"createRenderPipeline"}, *core)));
}
Value GpuDevice::createComputePipelineAsync(Value v) {
    return gpuPromise([&](const ev::Persistent& promise) {
        core->createComputePipelineAsync(gpuComputePipelineDescriptor(v, {"createComputePipelineAsync"}),
                                         settlePipeline<GpuComputePipeline>(promise));
    });
}
Value GpuDevice::createRenderPipelineAsync(Value v) {
    return gpuPromise([&](const ev::Persistent& promise) {
        core->createRenderPipelineAsync(gpuRenderPipelineDescriptor(v, {"createRenderPipelineAsync"}, *core),
                                        settlePipeline<GpuRenderPipeline>(promise));
    });
}

Value GpuDevice::createCommandEncoder(Value v) {
    const GpuPath call{"createCommandEncoder"};
    return gpuWrap<GpuCommandEncoder>(core->createCommandEncoder(GpuDict(v, call).label()));
}
Value GpuDevice::createRenderBundleEncoder(Value v) {
    return gpuWrap<GpuRenderBundleEncoder>(
        core->createRenderBundleEncoder(gpuRenderBundleEncoderDescriptor(v, {"createRenderBundleEncoder"}, *core)));
}
Value GpuDevice::createQuerySet(Value v) {
    const webgpu::QuerySetDescriptor d = gpuQuerySetDescriptor(v, {"createQuerySet"});
    if (d.type == webgpu::QueryType::Timestamp && !core->has(webgpu::FeatureName::TimestampQuery))
        ev::throwTypeError("createQuerySet: type is timestamp, which needs the feature timestamp-query");
    return gpuWrap<GpuQuerySet>(core->createQuerySet(d));
}
Value GpuDevice::importExternalTexture(Value v) { return gpuImportExternalTexture(core, v); }

void GpuDevice::pushErrorScope(Value filter) {
    const GpuPath call{"pushErrorScope"};
    core->pushErrorScope(gpuEnum<webgpu::ErrorFilter>(filter, {"filter", &call}));
}

Value GpuDevice::popErrorScope() {
    bool empty = false;
    const std::optional<GPUError> error = core->popErrorScope(&empty);
    if (empty) gpuDomError("OperationError", "popErrorScope: there is no error scope");
    if (!error) return ev::null();
    return hostArrayOf(2, [&](size_t i) {
        return i == 0 ? ev::fromUtf8(webgpu::nameOf(error->type)) : ev::fromUtf8(error->message);
    });
}

// --------------------------------------------------------------------- Install

void installWebGPUGlobals() {
    ev::bindClass<GpuAdapter>(false).nonConstructible().install();
    ev::bindClass<GpuDevice>(false)
        .nonConstructible()
        .prop<&GpuDevice::label, &GpuDevice::setLabel>("label")
        .method<&GpuDevice::destroy>("destroy")
        .method<&GpuDevice::createBuffer>("createBuffer")
        .method<&GpuDevice::createTexture>("createTexture")
        .method<&GpuDevice::createSampler>("createSampler")
        .method<&GpuDevice::createBindGroupLayout>("createBindGroupLayout")
        .method<&GpuDevice::createPipelineLayout>("createPipelineLayout")
        .method<&GpuDevice::createBindGroup>("createBindGroup")
        .method<&GpuDevice::createShaderModule>("createShaderModule")
        .method<&GpuDevice::createComputePipeline>("createComputePipeline")
        .method<&GpuDevice::createRenderPipeline>("createRenderPipeline")
        .method<&GpuDevice::createComputePipelineAsync>("createComputePipelineAsync")
        .method<&GpuDevice::createRenderPipelineAsync>("createRenderPipelineAsync")
        .method<&GpuDevice::createCommandEncoder>("createCommandEncoder")
        .method<&GpuDevice::createRenderBundleEncoder>("createRenderBundleEncoder")
        .method<&GpuDevice::createQuerySet>("createQuerySet")
        .method<&GpuDevice::importExternalTexture>("importExternalTexture")
        .method<&GpuDevice::pushErrorScope>("pushErrorScope")
        .method<&GpuDevice::popErrorScope>("popErrorScope")
        .install();
    gpuInstallQueue();
    gpuInstallResources();
    gpuInstallEncoders();
    gpuInstallCanvas();

    ObjectBuilder classes;
    const auto show = [&classes]<class Cell>(std::type_identity<Cell>) {
        classes.set(ev::ClassTraits<Cell>::jsName, gpuClass<Cell>().constructor());
    };
    show(std::type_identity<GpuQueue>{});
    show(std::type_identity<GpuBuffer>{});
    show(std::type_identity<GpuTexture>{});
    show(std::type_identity<GpuTextureView>{});
    show(std::type_identity<GpuExternalTexture>{});
    show(std::type_identity<GpuSampler>{});
    show(std::type_identity<GpuBindGroupLayout>{});
    show(std::type_identity<GpuPipelineLayout>{});
    show(std::type_identity<GpuBindGroup>{});
    show(std::type_identity<GpuShaderModule>{});
    show(std::type_identity<GpuComputePipeline>{});
    show(std::type_identity<GpuRenderPipeline>{});
    show(std::type_identity<GpuCommandBuffer>{});
    show(std::type_identity<GpuRenderBundle>{});
    show(std::type_identity<GpuQuerySet>{});
    show(std::type_identity<GpuRenderPassEncoder>{});
    show(std::type_identity<GpuRenderBundleEncoder>{});
    show(std::type_identity<GpuComputePassEncoder>{});
    show(std::type_identity<GpuCommandEncoder>{});
    show(std::type_identity<GpuCanvasContext>{});

    ObjectBuilder hooks;
    hooks.def("requestAdapter", 0, requestAdapter);
    hooks.def("requestDevice", 3, requestDevice);
    hooks.set("preferredFormat", ev::fromUtf8(webgpu::nameOf(webgpu::GPUCanvasContext::preferredFormat())));
    hooks.set("languageFeatures", textArray(gpuLanguageFeatures()));
    hooks.set("classes", classes.get());
    page().hooks.set(hooks.get());

    if (engine::Engine* eng = hostEngine()) eng->gpuCanvases().setWebGPUHooks({turn, waiting, endAllPages});
    // A frame's or a window's page ends with its realm.
    if (inChildCompartment())
        currentCompartment()->teardownHooks.push_back([id = currentCompartmentId()] {
            const auto it = pages().find(id);
            if (it == pages().end()) return;
            const std::shared_ptr<Page> ending = it->second;
            endPage(id, *ending);
            pages().erase(id);
        });

    // js/webgpu.js reads `__bro_webgpu` at its top level, and puts on it
    // `gpu`, handleOf, pipelineError and compilationInfo.
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ev::setProperty(global.get(), "__bro_webgpu", hooks.get());
    ev::runEntry(bro_webgpu_main);
    ev::deleteProperty(global.get(), "__bro_webgpu");
    for (const char* name : kWebGPUScriptGlobals) adoptGlobalProperty(name);
    if (const ev::GlobalValue navigator = ev::globalValue("navigator"); navigator.found && ev::isObject(navigator.value))
        ev::setProperty(navigator.value, "gpu", ev::getProperty(hooks.get(), "gpu"));
}

}  // namespace bro::bronze_host
