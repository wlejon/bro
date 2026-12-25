// WebGPU's descriptor dictionaries, member for member.

#include "bronze_host/webgpu_internal.h"

namespace bro::bronze_host {

namespace {

using namespace webgpu;

/// `"auto"`, or a GPUPipelineLayout.
std::shared_ptr<GPUPipelineLayout> pipelineLayout(const GpuDict& d) {
    const Value v = d.need("layout");
    if (ev::isString(v)) {
        if (ev::toUtf8(v) == "auto") return nullptr;
        gpuTypeError(d.path("layout"), "is not \"auto\" or a GPUPipelineLayout");
    }
    return gpuNeed<GpuPipelineLayout>(v, d.path("layout"));
}

void programmableStage(const GpuDict& d, ProgrammableStage& out) {
    out.module = gpuNeed<GpuShaderModule>(d.need("module"), d.path("module"));
    if (const Value v = d.get("entryPoint"); !ev::isUndefined(v)) out.entryPoint = hostDomString(v);
    const Value constants = d.get("constants");
    if (ev::isUndefined(constants)) return;
    const GpuPath at = d.path("constants");
    for (std::string& key : gpuKeys(constants, at)) {
        const GpuPath where{key.c_str(), &at, 0};
        const double value = gpuNumber(ev::getProperty(constants, key), where);
        if (!std::isfinite(value)) gpuTypeError(where, "is not a finite number");
        out.constants.emplace_back(std::move(key), value);
    }
}

std::vector<TextureFormat> viewFormats(const GpuDict& d, const GPUDevice& device) {
    std::vector<TextureFormat> out;
    const Value v = d.get("viewFormats");
    if (ev::isUndefined(v)) return out;
    const GpuPath at = d.path("viewFormats");
    const GpuList list(v, at);
    for (uint32_t i = 0; i < list.size(); ++i) {
        out.push_back(gpuFormat(list[i], list.path(i)));
        gpuAllow(device, out.back(), list.path(i));
    }
    return out;
}

BindGroupLayoutEntry layoutEntry(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    BindGroupLayoutEntry e;
    e.binding = d.needU32("binding");
    e.visibility = d.needU32("visibility");
    uint32_t members = 0;
    if (const Value b = d.get("buffer"); !ev::isUndefined(b)) {
        ++members;
        const GpuPath p = d.path("buffer");
        const GpuDict m(b, p);
        e.layout = BufferBindingLayout{m.enumeration("type", BufferBindingType::Uniform), m.boolean("hasDynamicOffset"),
                                       m.u64("minBindingSize", 0)};
    }
    if (const Value s = d.get("sampler"); !ev::isUndefined(s)) {
        ++members;
        const GpuPath p = d.path("sampler");
        const GpuDict m(s, p);
        e.layout = SamplerBindingLayout{m.enumeration("type", SamplerBindingType::Filtering)};
    }
    if (const Value t = d.get("texture"); !ev::isUndefined(t)) {
        ++members;
        const GpuPath p = d.path("texture");
        const GpuDict m(t, p);
        e.layout = TextureBindingLayout{m.enumeration("sampleType", TextureSampleType::Float),
                                        m.enumeration("viewDimension", TextureViewDimension::D2),
                                        m.boolean("multisampled")};
    }
    if (const Value t = d.get("storageTexture"); !ev::isUndefined(t)) {
        ++members;
        const GpuPath p = d.path("storageTexture");
        const GpuDict m(t, p);
        const TextureFormat format = m.needFormat("format");
        gpuAllow(device, format, m.path("format"));
        e.layout = StorageTextureBindingLayout{m.enumeration("access", StorageTextureAccess::WriteOnly), format,
                                               m.enumeration("viewDimension", TextureViewDimension::D2)};
    }
    if (const Value x = d.get("externalTexture"); !ev::isUndefined(x)) {
        ++members;
        const GpuPath p = d.path("externalTexture");
        const GpuDict m(x, p);
        e.layout = ExternalTextureBindingLayout{};
    }
    if (members != 1) e.layout = std::monostate{};
    return e;
}

BindGroupEntry groupEntry(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    BindGroupEntry e;
    e.binding = d.needU32("binding");
    const Value r = d.need("resource");
    if (const GpuTextureView* view = gpuCell<GpuTextureView>(r)) e.resource = view->core;
    else if (const GpuBuffer* buffer = gpuCell<GpuBuffer>(r)) e.resource = BufferBinding{buffer->core, 0, std::nullopt};
    else if (const GpuSampler* sampler = gpuCell<GpuSampler>(r)) e.resource = sampler->core;
    else if (const GpuTexture* texture = gpuCell<GpuTexture>(r)) e.resource = texture->core->createView();
    else if (const GpuExternalTexture* external = gpuCell<GpuExternalTexture>(r)) e.resource = external->core;
    else {
        const GpuPath p = d.path("resource");
        if (!ev::isObject(r) || ev::isUndefined(ev::getProperty(r, "buffer")))
            gpuTypeError(p, "is not a GPUSampler, GPUTexture, GPUTextureView, GPUBuffer, GPUBufferBinding or "
                            "GPUExternalTexture");
        const GpuDict m(r, p);
        BufferBinding b;
        b.buffer = gpuNeed<GpuBuffer>(m.need("buffer"), m.path("buffer"));
        b.offset = m.u64("offset", 0);
        b.size = m.optU64("size");
        e.resource = std::move(b);
    }
    return e;
}

VertexBufferLayout vertexBuffer(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    VertexBufferLayout b;
    b.arrayStride = d.needU64("arrayStride");
    b.stepMode = d.enumeration("stepMode", VertexStepMode::Vertex);
    const GpuPath p = d.path("attributes");
    const GpuList list(d.need("attributes"), p);
    for (uint32_t i = 0; i < list.size(); ++i) {
        const GpuPath q = list.path(i);
        const GpuDict a(list[i], q);
        b.attributes.push_back({a.needEnum<VertexFormat>("format"), a.needU64("offset"), a.needU32("shaderLocation")});
    }
    return b;
}

StencilFaceState stencilFace(const GpuDict& of, const char* name) {
    const GpuPath p = of.path(name);
    const GpuDict d(of.get(name), p);
    return {d.enumeration("compare", CompareFunction::Always), d.enumeration("failOp", StencilOperation::Keep),
            d.enumeration("depthFailOp", StencilOperation::Keep), d.enumeration("passOp", StencilOperation::Keep)};
}

DepthStencilState depthStencil(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    DepthStencilState s;
    s.format = d.needFormat("format");
    gpuAllow(device, s.format, d.path("format"));
    if (const Value w = d.get("depthWriteEnabled"); !ev::isUndefined(w)) s.depthWriteEnabled = ev::toBool(w);
    s.depthCompare = d.enumeration("depthCompare", CompareFunction::Undefined);
    s.stencilFront = stencilFace(d, "stencilFront");
    s.stencilBack = stencilFace(d, "stencilBack");
    s.stencilReadMask = d.u32("stencilReadMask", 0xFFFFFFFFu);
    s.stencilWriteMask = d.u32("stencilWriteMask", 0xFFFFFFFFu);
    s.depthBias = d.i32("depthBias", 0);
    s.depthBiasSlopeScale = d.f32("depthBiasSlopeScale", 0.0f);
    s.depthBiasClamp = d.f32("depthBiasClamp", 0.0f);
    return s;
}

BlendComponent blendComponent(const GpuDict& of, const char* name) {
    const GpuPath p = of.path(name);
    const GpuDict d(of.need(name), p);
    return {d.enumeration("operation", BlendOperation::Add), d.enumeration("srcFactor", BlendFactor::One),
            d.enumeration("dstFactor", BlendFactor::Zero)};
}

ColorTargetState colorTarget(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    ColorTargetState t;
    t.format = d.needFormat("format");
    gpuAllow(device, t.format, d.path("format"));
    if (const Value b = d.get("blend"); !ev::isUndefined(b)) {
        const GpuPath p = d.path("blend");
        const GpuDict m(b, p);
        t.blend = BlendState{blendComponent(m, "color"), blendComponent(m, "alpha")};
    }
    t.writeMask = d.u32("writeMask", ColorWrite::All);
    return t;
}

/// A view, or a texture, which stands for its default view.
std::shared_ptr<GPUTextureView> viewOf(Value v, const GpuPath& at) {
    if (const GpuTextureView* view = gpuCell<GpuTextureView>(v)) return view->core;
    if (const GpuTexture* texture = gpuCell<GpuTexture>(v)) return texture->core->createView();
    gpuTypeError(at, "is not a GPUTextureView or a GPUTexture");
}

std::optional<PassTimestampWrites> timestampWrites(const GpuDict& of) {
    const Value v = of.get("timestampWrites");
    if (ev::isUndefined(v)) return std::nullopt;
    const GpuPath p = of.path("timestampWrites");
    const GpuDict d(v, p);
    PassTimestampWrites w;
    w.querySet = gpuNeed<GpuQuerySet>(d.need("querySet"), d.path("querySet"));
    w.beginningOfPassWriteIndex = d.optU32("beginningOfPassWriteIndex");
    w.endOfPassWriteIndex = d.optU32("endOfPassWriteIndex");
    return w;
}

RenderPassColorAttachment colorAttachment(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    RenderPassColorAttachment a;
    a.view = viewOf(d.need("view"), d.path("view"));
    a.depthSlice = d.optU32("depthSlice");
    if (const Value r = d.get("resolveTarget"); !ev::isUndefined(r)) a.resolveTarget = viewOf(r, d.path("resolveTarget"));
    if (const Value c = d.get("clearValue"); !ev::isUndefined(c)) a.clearValue = gpuColor(c, d.path("clearValue"));
    a.loadOp = d.needEnum<LoadOp>("loadOp");
    a.storeOp = d.needEnum<StoreOp>("storeOp");
    return a;
}

RenderPassDepthStencilAttachment depthAttachment(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    RenderPassDepthStencilAttachment a;
    a.view = viewOf(d.need("view"), d.path("view"));
    a.depthClearValue = d.optF32("depthClearValue");
    a.depthLoadOp = d.enumeration("depthLoadOp", LoadOp::Undefined);
    a.depthStoreOp = d.enumeration("depthStoreOp", StoreOp::Undefined);
    a.depthReadOnly = d.boolean("depthReadOnly");
    a.stencilClearValue = d.u32("stencilClearValue", 0);
    a.stencilLoadOp = d.enumeration("stencilLoadOp", LoadOp::Undefined);
    a.stencilStoreOp = d.enumeration("stencilStoreOp", StoreOp::Undefined);
    a.stencilReadOnly = d.boolean("stencilReadOnly");
    return a;
}

}  // namespace

BufferDescriptor gpuBufferDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    BufferDescriptor b;
    b.label = d.label();
    b.size = d.needU64("size");
    b.usage = d.needU32("usage");
    b.mappedAtCreation = d.boolean("mappedAtCreation");
    return b;
}

TextureDescriptor gpuTextureDescriptor(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    TextureDescriptor t;
    t.label = d.label();
    t.size = gpuExtent(d.need("size"), d.path("size"));
    t.mipLevelCount = d.u32("mipLevelCount", 1);
    t.sampleCount = d.u32("sampleCount", 1);
    t.dimension = d.enumeration("dimension", TextureDimension::D2);
    t.format = d.needFormat("format");
    gpuAllow(device, t.format, d.path("format"));
    t.usage = d.needU32("usage");
    t.viewFormats = viewFormats(d, device);
    return t;
}

TextureViewDescriptor gpuTextureViewDescriptor(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    TextureViewDescriptor t;
    t.label = d.label();
    t.format = d.format("format");
    gpuAllow(device, t.format, d.path("format"));
    t.dimension = d.enumeration("dimension", TextureViewDimension::Undefined);
    t.usage = d.u32("usage", 0);
    t.aspect = d.enumeration("aspect", TextureAspect::All);
    t.baseMipLevel = d.u32("baseMipLevel", 0);
    t.mipLevelCount = d.optU32("mipLevelCount");
    t.baseArrayLayer = d.u32("baseArrayLayer", 0);
    t.arrayLayerCount = d.optU32("arrayLayerCount");
    return t;
}

SamplerDescriptor gpuSamplerDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    SamplerDescriptor s;
    s.label = d.label();
    s.addressModeU = d.enumeration("addressModeU", AddressMode::ClampToEdge);
    s.addressModeV = d.enumeration("addressModeV", AddressMode::ClampToEdge);
    s.addressModeW = d.enumeration("addressModeW", AddressMode::ClampToEdge);
    s.magFilter = d.enumeration("magFilter", FilterMode::Nearest);
    s.minFilter = d.enumeration("minFilter", FilterMode::Nearest);
    s.mipmapFilter = d.enumeration("mipmapFilter", FilterMode::Nearest);
    s.lodMinClamp = d.f32("lodMinClamp", 0.0f);
    s.lodMaxClamp = d.f32("lodMaxClamp", 32.0f);
    s.compare = d.enumeration("compare", CompareFunction::Undefined);
    // [Clamp], as the standard has it here alone.
    if (const Value a = d.get("maxAnisotropy"); !ev::isUndefined(a)) {
        const double most = gpuNumber(a, d.path("maxAnisotropy"));
        s.maxAnisotropy = most >= 65535.0 ? uint16_t{65535} : most > 0.0 ? static_cast<uint16_t>(most + 0.5) : uint16_t{0};
    }
    return s;
}

BindGroupLayoutDescriptor gpuBindGroupLayoutDescriptor(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    BindGroupLayoutDescriptor b;
    b.label = d.label();
    const GpuPath p = d.path("entries");
    const GpuList list(d.need("entries"), p);
    b.entries.reserve(list.size());
    for (uint32_t i = 0; i < list.size(); ++i) b.entries.push_back(layoutEntry(list[i], list.path(i), device));
    return b;
}

PipelineLayoutDescriptor gpuPipelineLayoutDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    PipelineLayoutDescriptor l;
    l.label = d.label();
    const GpuPath p = d.path("bindGroupLayouts");
    const GpuList list(d.need("bindGroupLayouts"), p);
    for (uint32_t i = 0; i < list.size(); ++i) {
        const Value group = list[i];
        if (ev::isNull(group) || ev::isUndefined(group)) l.bindGroupLayouts.push_back(nullptr);
        else l.bindGroupLayouts.push_back(gpuNeed<GpuBindGroupLayout>(group, list.path(i)));
    }
    return l;
}

BindGroupDescriptor gpuBindGroupDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    BindGroupDescriptor b;
    b.label = d.label();
    b.layout = gpuNeed<GpuBindGroupLayout>(d.need("layout"), d.path("layout"));
    const GpuPath p = d.path("entries");
    const GpuList list(d.need("entries"), p);
    b.entries.reserve(list.size());
    for (uint32_t i = 0; i < list.size(); ++i) b.entries.push_back(groupEntry(list[i], list.path(i)));
    return b;
}

ComputePipelineDescriptor gpuComputePipelineDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    ComputePipelineDescriptor c;
    c.label = d.label();
    c.layout = pipelineLayout(d);
    const GpuPath p = d.path("compute");
    const GpuDict stage(d.need("compute"), p);
    programmableStage(stage, c.compute);
    return c;
}

RenderPipelineDescriptor gpuRenderPipelineDescriptor(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    RenderPipelineDescriptor r;
    r.label = d.label();
    r.layout = pipelineLayout(d);
    {
        const GpuPath p = d.path("vertex");
        const GpuDict vertex(d.need("vertex"), p);
        programmableStage(vertex, r.vertex);
        if (const Value buffers = vertex.get("buffers"); !ev::isUndefined(buffers)) {
            const GpuPath q = vertex.path("buffers");
            const GpuList list(buffers, q);
            for (uint32_t i = 0; i < list.size(); ++i) {
                const Value b = list[i];
                if (ev::isNull(b) || ev::isUndefined(b)) r.vertex.buffers.push_back(std::nullopt);
                else r.vertex.buffers.push_back(vertexBuffer(b, list.path(i)));
            }
        }
    }
    {
        const GpuPath p = d.path("primitive");
        const GpuDict m(d.get("primitive"), p);
        r.primitive.topology = m.enumeration("topology", PrimitiveTopology::TriangleList);
        r.primitive.stripIndexFormat = m.enumeration("stripIndexFormat", IndexFormat::Undefined);
        r.primitive.frontFace = m.enumeration("frontFace", FrontFace::Ccw);
        r.primitive.cullMode = m.enumeration("cullMode", CullMode::NoCull);
        r.primitive.unclippedDepth = m.boolean("unclippedDepth");
    }
    if (const Value s = d.get("depthStencil"); !ev::isUndefined(s))
        r.depthStencil = depthStencil(s, d.path("depthStencil"), device);
    {
        const GpuPath p = d.path("multisample");
        const GpuDict m(d.get("multisample"), p);
        r.multisample.count = m.u32("count", 1);
        r.multisample.mask = m.u32("mask", 0xFFFFFFFFu);
        r.multisample.alphaToCoverageEnabled = m.boolean("alphaToCoverageEnabled");
    }
    if (const Value f = d.get("fragment"); !ev::isUndefined(f)) {
        const GpuPath p = d.path("fragment");
        const GpuDict fragment(f, p);
        r.fragment.emplace();
        programmableStage(fragment, *r.fragment);
        const GpuPath q = fragment.path("targets");
        const GpuList list(fragment.need("targets"), q);
        for (uint32_t i = 0; i < list.size(); ++i) {
            const Value t = list[i];
            if (ev::isNull(t) || ev::isUndefined(t)) r.fragment->targets.push_back(std::nullopt);
            else r.fragment->targets.push_back(colorTarget(t, list.path(i), device));
        }
    }
    return r;
}

QuerySetDescriptor gpuQuerySetDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    QuerySetDescriptor q;
    q.label = d.label();
    q.type = d.needEnum<QueryType>("type");
    q.count = d.needU32("count");
    return q;
}

RenderBundleEncoderDescriptor gpuRenderBundleEncoderDescriptor(Value v, const GpuPath& at, const GPUDevice& device) {
    const GpuDict d(v, at);
    RenderBundleEncoderDescriptor b;
    b.label = d.label();
    const GpuPath p = d.path("colorFormats");
    const GpuList list(d.need("colorFormats"), p);
    for (uint32_t i = 0; i < list.size(); ++i) {
        const Value f = list[i];
        const bool none = ev::isNull(f) || ev::isUndefined(f);
        b.colorFormats.push_back(none ? TextureFormat::Undefined : gpuFormat(f, list.path(i)));
        gpuAllow(device, b.colorFormats.back(), list.path(i));
    }
    b.depthStencilFormat = d.format("depthStencilFormat");
    gpuAllow(device, b.depthStencilFormat, d.path("depthStencilFormat"));
    b.sampleCount = d.u32("sampleCount", 1);
    b.depthReadOnly = d.boolean("depthReadOnly");
    b.stencilReadOnly = d.boolean("stencilReadOnly");
    return b;
}

RenderPassDescriptor gpuRenderPassDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    RenderPassDescriptor r;
    r.label = d.label();
    const GpuPath p = d.path("colorAttachments");
    const GpuList list(d.need("colorAttachments"), p);
    for (uint32_t i = 0; i < list.size(); ++i) {
        const Value a = list[i];
        if (ev::isNull(a) || ev::isUndefined(a)) r.colorAttachments.push_back(std::nullopt);
        else r.colorAttachments.push_back(colorAttachment(a, list.path(i)));
    }
    if (const Value a = d.get("depthStencilAttachment"); !ev::isUndefined(a))
        r.depthStencilAttachment = depthAttachment(a, d.path("depthStencilAttachment"));
    if (const Value q = d.get("occlusionQuerySet"); !ev::isUndefined(q))
        r.occlusionQuerySet = gpuNeed<GpuQuerySet>(q, d.path("occlusionQuerySet"));
    r.timestampWrites = timestampWrites(d);
    r.maxDrawCount = d.u64("maxDrawCount", r.maxDrawCount);
    return r;
}

ComputePassDescriptor gpuComputePassDescriptor(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    ComputePassDescriptor c;
    c.label = d.label();
    c.timestampWrites = timestampWrites(d);
    return c;
}

TexelCopyBufferLayout gpuTexelCopyBufferLayout(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    TexelCopyBufferLayout l;
    l.offset = d.u64("offset", 0);
    l.bytesPerRow = d.optU32("bytesPerRow");
    l.rowsPerImage = d.optU32("rowsPerImage");
    return l;
}

TexelCopyBufferInfo gpuTexelCopyBufferInfo(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    TexelCopyBufferInfo b;
    static_cast<TexelCopyBufferLayout&>(b) = gpuTexelCopyBufferLayout(v, at);
    b.buffer = gpuNeed<GpuBuffer>(d.need("buffer"), d.path("buffer"));
    return b;
}

TexelCopyTextureInfo gpuTexelCopyTextureInfo(Value v, const GpuPath& at) {
    const GpuDict d(v, at);
    TexelCopyTextureInfo t;
    t.texture = gpuNeed<GpuTexture>(d.need("texture"), d.path("texture"));
    t.mipLevel = d.u32("mipLevel", 0);
    if (const Value o = d.get("origin"); !ev::isUndefined(o)) t.origin = gpuOrigin(o, d.path("origin"));
    t.aspect = d.enumeration("aspect", TextureAspect::All);
    return t;
}

}  // namespace bro::bronze_host
