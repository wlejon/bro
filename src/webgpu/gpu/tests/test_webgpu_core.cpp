// bro_webgpu_core_test: WebGPU's native objects on a headless Vulkan device.
// Validation and error scopes, mapping, copies, a compute pass, a render
// pass, a canvas, and losing the device. The shaders are brokernel's, their
// reflection written by hand.
//
// assert() is the check, so it must survive a Release build. Under
// BRO_VK_VALIDATION=1 (tests/run_tests.sh) a validation error fails it too.
#undef NDEBUG

#include "webgpu/gpu/webgpu.h"

#include "render/kernel_shader.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace bro;
using namespace bro::webgpu;

namespace {

constexpr const char* kShaders = R"(
@binding(0, 0) var data: buffer<u32>;

@compute @workgroup_size(4, 1, 1)
fn doubled() {
    let i = global_id().x;
    data[i] = data[i] * 2u;
}

@vertex fn upper_half() {
    let k = vertex_index();
    set_vertex_position(vec4<f32>(select(k == 0, -3.0, select(k == 1, 3.0, 0.0)), select(k == 2, 6.0, 0.0), 0.5, 1.0));
}

@fragment fn green() {
    set_frag_color(vec4<f32>(0.0, 1.0, 0.0, 1.0));
}
)";

std::shared_ptr<GPUShaderModule> shader(GPUDevice& device, const char* entry, uint32_t stage) {
    std::string error;
    render::KernelShader k = render::compileKernelShader(kShaders, "webgpu_test.bk", entry, &error);
    if (!k) std::cerr << error << std::endl;
    assert(k);
    ShaderModuleDescriptor d;
    d.label = entry;
    d.spirv = std::move(k.spirv);
    ShaderEntryPoint e;
    e.name = k.entry;
    e.stage = stage;
    if (stage == ShaderStage::Compute) {
        ShaderResource r;
        r.name = "data";
        r.bufferType = BufferBindingType::Storage;
        r.minBindingSize = 4;
        d.reflection.resources.push_back(r);
        e.resources.push_back(0);
        e.workgroupSize = {4, 1, 1};
    }
    if (stage == ShaderStage::Fragment) {
        ShaderVariable out;
        out.location = 0;
        e.outputs.push_back(out);
    }
    d.reflection.entryPoints.push_back(e);
    return device.createShaderModule(std::move(d));
}

// The error `fn` makes, by a scope around it.
template <class Fn>
std::optional<GPUError> errorOf(GPUDevice& device, Fn fn) {
    device.pushErrorScope(ErrorFilter::Validation);
    fn();
    return device.popErrorScope();
}

std::shared_ptr<GPUBuffer> buffer(GPUDevice& device, uint64_t size, uint32_t usage) {
    BufferDescriptor d;
    d.size = size;
    d.usage = usage;
    return device.createBuffer(d);
}

std::vector<uint8_t> read(GPUDevice& device, GPUBuffer& b) {
    std::vector<uint8_t> out;
    bool called = false;
    b.mapAsync(MapMode::Read, 0, {}, [&](PromiseStatus status, const std::string&) {
        called = true;
        assert(status == PromiseStatus::Resolved);
        const GPUBuffer::MappedRange range = b.getMappedRange(0, {});
        assert(range.data && range.size == b.size());
        out.resize(static_cast<size_t>(range.size));
        std::memcpy(out.data(), range.data, out.size());
        b.unmap();
    });
    assert(!called && b.mapState() == BufferMapState::Pending);
    device.finish();
    assert(called && b.mapState() == BufferMapState::Unmapped);
    return out;
}

void testLimitsAndErrors(render::VulkanContext& context) {
    auto adapter = GPUAdapter::request(context);
    assert(adapter && adapter->features().has(FeatureName::CoreFeaturesAndLimits));
    DeviceDescriptor wrong;
    wrong.requiredLimits = {{"maxBindGroups", 1000}};
    assert(adapter->requestDevice(wrong).failure == DeviceRequest::Failure::OperationError);
    auto device = adapter->requestDevice().device;
    assert(device && device->limits().maxBindGroups == 4);
    assert(adapter->requestDevice().failure == DeviceRequest::Failure::OperationError);

    bool empty = false;
    assert(!device->popErrorScope(&empty) && empty);
    std::shared_ptr<GPUBuffer> bad;
    assert(errorOf(*device, [&] { bad = buffer(*device, 16, BufferUsage::MapRead | BufferUsage::Vertex); }));
    assert(bad && !bad->valid());
    // An invalid object makes another.
    BindGroupLayoutDescriptor ld;
    ld.entries = {{0, ShaderStage::Compute, BufferBindingLayout{BufferBindingType::Storage}}};
    auto layout = device->createBindGroupLayout(ld);
    BindGroupDescriptor gd;
    gd.layout = layout;
    gd.entries = {{0, BufferBinding{bad, 0, {}}}};
    std::shared_ptr<GPUBindGroup> group;
    assert(errorOf(*device, [&] { group = device->createBindGroup(gd); }) && !group->valid());

    TextureDescriptor td;
    td.size = {4, 4, 1};
    td.format = TextureFormat::RGBA8Snorm;
    td.usage = TextureUsage::RenderAttachment;
    assert(errorOf(*device, [&] { device->createTexture(td); }));

    // A bad command is reported by finish(), and what it made is not submitted.
    auto encoder = device->createCommandEncoder();
    auto source = buffer(*device, 16, BufferUsage::CopySrc);
    auto plain = buffer(*device, 16, BufferUsage::CopyDst);
    assert(!errorOf(*device, [&] { encoder->copyBufferToBuffer(source, 0, plain, 0, 32); }));
    std::shared_ptr<GPUCommandBuffer> commands;
    assert(errorOf(*device, [&] { commands = encoder->finish(); }));
    assert(errorOf(*device, [&] { device->queue()->submit({commands}); }));

    // Submitting what is mapped, or twice.
    BufferDescriptor md;
    md.size = 16;
    md.usage = BufferUsage::CopySrc;
    md.mappedAtCreation = true;
    auto mapped = device->createBuffer(md);
    encoder = device->createCommandEncoder();
    encoder->copyBufferToBuffer(mapped, 0, plain, 0);
    commands = encoder->finish();
    assert(errorOf(*device, [&] { device->queue()->submit({commands}); }));
    mapped->unmap();
    device->destroy();
    assert(device->lost() && device->lost()->reason == DeviceLostReason::Destroyed);
}

void testBuffers(GPUDevice& device) {
    BufferDescriptor d;
    d.size = 16;
    d.usage = BufferUsage::CopySrc;
    d.mappedAtCreation = true;
    auto source = device.createBuffer(d);
    const uint32_t values[4] = {1, 2, 3, 4};
    const auto range = source->getMappedRange(0, {});
    assert(range.data && !source->getMappedRange(8, {}).data);   // overlaps
    std::memcpy(range.data, values, 16);
    source->unmap();

    // Copied, and zero where nothing was written.
    auto target = buffer(device, 32, BufferUsage::MapRead | BufferUsage::CopyDst);
    auto middle = buffer(device, 32, BufferUsage::CopySrc | BufferUsage::CopyDst);
    auto encoder = device.createCommandEncoder();
    encoder->copyBufferToBuffer(source, 0, middle, 16, 16);
    encoder->copyBufferToBuffer(middle, 0, target, 0);
    device.queue()->submit({encoder->finish()});
    uint32_t got[8];
    std::memcpy(got, read(device, *target).data(), 32);
    for (int i = 0; i < 4; ++i) assert(got[i] == 0 && got[4 + i] == values[i]);

    const uint32_t nine = 9;
    assert(device.queue()->writeBuffer(target, 4, &nine, 4));
    assert(!device.queue()->writeBuffer(target, 4, &nine, 3));
    std::memcpy(got, read(device, *target).data(), 32);
    assert(got[1] == 9 && got[4] == 1);

    bool aborted = false;
    target->mapAsync(MapMode::Read, 0, {}, [&](PromiseStatus s, const std::string&) {
        aborted = s == PromiseStatus::AbortError;
    });
    target->unmap();
    assert(aborted);
    device.finish();
}

void testCompute(GPUDevice& device) {
    ComputePipelineDescriptor d;
    d.compute.module = shader(device, "doubled", ShaderStage::Compute);
    std::shared_ptr<GPUComputePipeline> pipeline;
    device.createComputePipelineAsync(d, [&](std::shared_ptr<GPUComputePipeline> p, GPUError e) {
        if (!p) std::cerr << e.message << std::endl;
        pipeline = std::move(p);
    });
    device.finish();
    assert(pipeline && pipeline->valid());

    auto data = buffer(device, 16, BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst);
    const uint32_t values[4] = {1, 2, 3, 4};
    device.queue()->writeBuffer(data, 0, values, 16);
    BindGroupDescriptor g;
    g.layout = pipeline->getBindGroupLayout(0);
    g.entries = {{0, BufferBinding{data, 0, {}}}};
    auto group = device.createBindGroup(g);
    assert(group->valid());

    auto target = buffer(device, 16, BufferUsage::MapRead | BufferUsage::CopyDst);
    auto encoder = device.createCommandEncoder();
    auto pass = encoder->beginComputePass();
    pass->setPipeline(pipeline);
    pass->setBindGroup(0, group);
    pass->dispatchWorkgroups(1);
    pass->dispatchWorkgroups(1);   // ordered after the first
    pass->end();
    encoder->copyBufferToBuffer(data, 0, target, 0);
    device.queue()->submit({encoder->finish()});
    uint32_t got[4];
    std::memcpy(got, read(device, *target).data(), 16);
    for (int i = 0; i < 4; ++i) assert(got[i] == values[i] * 4);

    encoder = device.createCommandEncoder();
    pass = encoder->beginComputePass();
    pass->setPipeline(pipeline);
    pass->dispatchWorkgroups(1);
    pass->end();
    assert(errorOf(device, [&] { encoder->finish(); }));   // no group
}

std::shared_ptr<GPURenderPipeline> greenPipeline(GPUDevice& device, TextureFormat format) {
    RenderPipelineDescriptor d;
    d.vertex.module = shader(device, "upper_half", ShaderStage::Vertex);
    FragmentState f;
    f.module = shader(device, "green", ShaderStage::Fragment);
    ColorTargetState target;
    target.format = format;
    f.targets.push_back(target);
    d.fragment = f;
    d.primitive.cullMode = CullMode::Back;   // the triangle is counter-clockwise, y up
    auto pipeline = device.createRenderPipeline(d);
    assert(pipeline->valid());
    return pipeline;
}

void drawGreen(const std::shared_ptr<GPUTextureView>& view, const std::shared_ptr<GPURenderPipeline>& pipeline,
               GPUCommandEncoder& encoder) {
    RenderPassDescriptor d;
    RenderPassColorAttachment color;
    color.view = view;
    color.loadOp = LoadOp::Clear;
    color.storeOp = StoreOp::Store;
    color.clearValue = {1, 0, 0, 1};
    d.colorAttachments.push_back(color);
    auto pass = encoder.beginRenderPass(d);
    pass->setPipeline(pipeline);
    pass->draw(3);
    pass->end();
}

void testRender(GPUDevice& device) {
    TextureDescriptor d;
    d.size = {64, 8, 1};
    d.format = TextureFormat::RGBA8Unorm;
    d.usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc | TextureUsage::CopyDst;
    auto texture = device.createTexture(d);
    auto target = buffer(device, 256 * 8, BufferUsage::MapRead | BufferUsage::CopyDst);
    auto encoder = device.createCommandEncoder();
    drawGreen(texture->createView(), greenPipeline(device, d.format), *encoder);
    TexelCopyTextureInfo from;
    from.texture = texture;
    TexelCopyBufferInfo to;
    to.buffer = target;
    to.bytesPerRow = 256;
    encoder->copyTextureToBuffer(from, to, {64, 8, 1});
    device.queue()->submit({encoder->finish()});
    std::vector<uint8_t> pixels = read(device, *target);
    const uint8_t green[4] = {0, 255, 0, 255}, red[4] = {255, 0, 0, 255};
    assert(std::memcmp(&pixels[0], green, 4) == 0);
    assert(std::memcmp(&pixels[256 * 7], red, 4) == 0);

    // writeTexture, its rows padded.
    std::vector<uint8_t> rows(20 * 2, 7);
    TexelCopyBufferLayout layout;
    layout.bytesPerRow = 20;
    device.queue()->writeTexture(from, rows.data(), rows.size(), layout, {4, 2, 1});
    encoder = device.createCommandEncoder();
    encoder->copyTextureToBuffer(from, to, {64, 8, 1});
    device.queue()->submit({encoder->finish()});
    pixels = read(device, *target);
    assert(pixels[15] == 7 && pixels[256] == 7 && std::memcmp(&pixels[16], green, 4) == 0);
}

void testCanvas(render::VulkanContext& context, const std::shared_ptr<GPUDevice>& device) {
    GPUCanvasContext canvas(context, 16, 16);
    assert(!canvas.getCurrentTexture() && !canvas.frameEnd());
    CanvasConfiguration c;
    c.device = device;
    c.format = GPUCanvasContext::preferredFormat();
    assert(canvas.configure(c));
    auto pipeline = greenPipeline(*device, c.format);
    std::shared_ptr<GPUTexture> last;
    for (int frame = 0; frame < 4; ++frame) {
        context.frames().beginFrame();
        auto texture = canvas.getCurrentTexture();
        assert(texture->valid() && texture == canvas.getCurrentTexture() && texture != last);
        auto encoder = device->createCommandEncoder();
        drawGreen(texture->createView(), pipeline, *encoder);
        device->queue()->submit({encoder->finish()});
        const render::LayerImage image = canvas.frameEnd();
        assert(image && image.width == 16 && image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        last = texture;
    }
    // The frame's texture has expired.
    auto encoder = device->createCommandEncoder();
    drawGreen(last->createView(), pipeline, *encoder);
    auto commands = encoder->finish();
    assert(errorOf(*device, [&] { device->queue()->submit({commands}); }));

    std::vector<uint8_t> pixels;
    assert(canvas.readPixels(pixels) && pixels.size() == 16 * 16 * 4);
    assert(pixels[1] == 255 && pixels[0] == 0 && pixels[15 * 16 * 4] == 255);
    canvas.resize(8, 8);
    assert(!canvas.front() && !canvas.readPixels(pixels));
}

} // namespace

int main() {
    render::VulkanContextConfig config;
    config.headless = true;
    render::VulkanContext context(config);
    if (!context.init()) {
        std::cerr << "FAILED: no Vulkan device" << std::endl;
        return 1;
    }
    if (!GPUAdapter::request(context)) {
        std::cout << "SKIPPED: the device has no synchronization2" << std::endl;
        return 0;
    }
    testLimitsAndErrors(context);
    {
        auto device = GPUAdapter::request(context)->requestDevice().device;
        std::vector<std::string> uncaught;
        device->setUncapturedErrorHandler([&](const GPUError& e) { uncaught.push_back(e.message); });
        testBuffers(*device);
        testCompute(*device);
        testRender(*device);
        testCanvas(context, device);
        for (const std::string& message : uncaught) std::cerr << message << std::endl;
        assert(uncaught.empty());
        bool lost = false;
        device->whenLost([&](const DeviceLostInfo&) { lost = true; });
        device->destroy();
        assert(lost);
    }
    assert(render::vulkanValidationErrorCount() == 0);
    std::cout << "bro_webgpu_core_test: PASSED" << std::endl;
    return 0;
}
