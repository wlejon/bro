#include "webgpu/gpu/pipelines.h"

#include "render/vulkan_context.h"
#include "render/vulkan_pipeline_cache.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace bro::webgpu {

namespace {

VkPrimitiveTopology vkTopology(PrimitiveTopology t) {
    switch (t) {
    case PrimitiveTopology::PointList: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case PrimitiveTopology::LineList: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case PrimitiveTopology::LineStrip: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case PrimitiveTopology::TriangleList: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case PrimitiveTopology::TriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    }
    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

// CompareFunction's order is VkCompareOp's, after Undefined.
VkCompareOp vkCompare(CompareFunction f) {
    return f == CompareFunction::Undefined ? VK_COMPARE_OP_ALWAYS
                                           : static_cast<VkCompareOp>(static_cast<int>(f) - 1);
}

VkStencilOp vkStencilOp(StencilOperation op) {
    switch (op) {
    case StencilOperation::Keep: return VK_STENCIL_OP_KEEP;
    case StencilOperation::Zero: return VK_STENCIL_OP_ZERO;
    case StencilOperation::Replace: return VK_STENCIL_OP_REPLACE;
    case StencilOperation::Invert: return VK_STENCIL_OP_INVERT;
    case StencilOperation::IncrementClamp: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case StencilOperation::DecrementClamp: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case StencilOperation::IncrementWrap: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case StencilOperation::DecrementWrap: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    }
    return VK_STENCIL_OP_KEEP;
}

VkBlendFactor vkBlendFactor(BlendFactor f) {
    switch (f) {
    case BlendFactor::Zero: return VK_BLEND_FACTOR_ZERO;
    case BlendFactor::One: return VK_BLEND_FACTOR_ONE;
    case BlendFactor::Src: return VK_BLEND_FACTOR_SRC_COLOR;
    case BlendFactor::OneMinusSrc: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case BlendFactor::SrcAlpha: return VK_BLEND_FACTOR_SRC_ALPHA;
    case BlendFactor::OneMinusSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::Dst: return VK_BLEND_FACTOR_DST_COLOR;
    case BlendFactor::OneMinusDst: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case BlendFactor::DstAlpha: return VK_BLEND_FACTOR_DST_ALPHA;
    case BlendFactor::OneMinusDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case BlendFactor::SrcAlphaSaturated: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case BlendFactor::Constant: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case BlendFactor::OneMinusConstant: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case BlendFactor::Src1: return VK_BLEND_FACTOR_SRC1_COLOR;
    case BlendFactor::OneMinusSrc1: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case BlendFactor::Src1Alpha: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case BlendFactor::OneMinusSrc1Alpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkBlendOp vkBlendOp(BlendOperation op) {
    switch (op) {
    case BlendOperation::Add: return VK_BLEND_OP_ADD;
    case BlendOperation::Subtract: return VK_BLEND_OP_SUBTRACT;
    case BlendOperation::ReverseSubtract: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case BlendOperation::Min: return VK_BLEND_OP_MIN;
    case BlendOperation::Max: return VK_BLEND_OP_MAX;
    }
    return VK_BLEND_OP_ADD;
}

bool usesSrc1(const BlendComponent& c) {
    return c.srcFactor >= BlendFactor::Src1 || c.dstFactor >= BlendFactor::Src1;
}
bool readsSrcAlpha(BlendFactor f) {
    return f == BlendFactor::SrcAlpha || f == BlendFactor::OneMinusSrcAlpha || f == BlendFactor::SrcAlphaSaturated;
}

ScalarType formatScalar(TextureFormat format) {
    const uint8_t types = formatInfo(format).sampleTypes;
    return types & SampleTypeBit::Sint ? ScalarType::Sint32
           : types & SampleTypeBit::Uint ? ScalarType::Uint32
                                         : ScalarType::Float32;
}
bool sameBase(ScalarType a, ScalarType b) {
    const auto base = [](ScalarType t) { return t == ScalarType::Float16 ? ScalarType::Float32 : t; };
    return base(a) == base(b);
}

} // namespace

void RenderTargetLayout::trim() {
    while (!colorFormats.empty() && colorFormats.back() == TextureFormat::Undefined) colorFormats.pop_back();
}

GPURenderPipeline::GPURenderPipeline(std::shared_ptr<GPUDevice> dev, const RenderPipelineDescriptor& d)
    : PipelineBase(std::move(dev), "RenderPipeline", d.label), desc_(d) {
    if (device().lost()) return;
    if (std::string why = validate(d); !why.empty()) {
        device().validationError("createRenderPipeline: " + describe() + ": " + why);
        return;
    }
    if (d.depthStencil) vkDepthFormat_ = vkImageFormat(device().context().physicalDevice(), d.depthStencil->format);
    checked_ = true;
}

GPURenderPipeline::~GPURenderPipeline() { releaseNative(); }

std::string GPURenderPipeline::validate(const RenderPipelineDescriptor& d) {
    std::string why = resolveStage(d.vertex, ShaderStage::Vertex, vertex_);
    if (why.empty() && d.fragment) why = resolveStage(*d.fragment, ShaderStage::Fragment, fragment_);
    if (!why.empty()) return why;
    std::vector<const PipelineStage*> stages{&vertex_};
    if (d.fragment) stages.push_back(&fragment_);
    why = resolveLayout(d.layout, stages);
    if (why.empty()) why = validateVertex();
    if (!why.empty()) return why;

    if (d.primitive.stripIndexFormat != IndexFormat::Undefined && !isStrip())
        return "a stripIndexFormat goes only with a strip";
    if (d.primitive.unclippedDepth && !device().has(FeatureName::DepthClipControl))
        return "unclippedDepth needs the feature depth-clip-control";
    if (d.multisample.count != 1 && d.multisample.count != 4) return "the sample count is neither 1 nor 4";
    if (why = validateDepthStencil(); !why.empty()) return why;
    if (why = validateTargets(); !why.empty()) return why;
    return d.fragment ? validateInterStage() : std::string();
}

std::string GPURenderPipeline::validateVertex() {
    const Limits& l = device().limits();
    const auto& buffers = desc_.vertex.buffers;
    if (buffers.size() > l.maxVertexBuffers) return "more vertex buffers than maxVertexBuffers";
    if (buffers.size() + layout_->groupCount() > l.maxBindGroupsPlusVertexBuffers)
        return "more bind groups and vertex buffers than maxBindGroupsPlusVertexBuffers";
    std::array<const VertexAttribute*, 32> byLocation{};
    size_t attributes = 0;
    slots_.assign(buffers.size(), {});
    for (size_t i = 0; i < buffers.size(); ++i) {
        if (!buffers[i]) continue;
        const VertexBufferLayout& b = *buffers[i];
        const std::string at = "vertex buffer " + std::to_string(i) + ": ";
        if (b.arrayStride > l.maxVertexBufferArrayStride) return at + "its stride is more than maxVertexBufferArrayStride";
        if (b.arrayStride % 4 != 0) return at + "its stride is not a multiple of 4";
        VertexSlot& slot = slots_[i];
        slot.used = true;
        slot.stride = b.arrayStride;
        slot.stepMode = b.stepMode;
        for (const VertexAttribute& a : b.attributes) {
            const uint64_t bytes = vertexFormatInfo(a.format).bytes;
            const uint64_t reach = b.arrayStride == 0 ? l.maxVertexBufferArrayStride : b.arrayStride;
            if (a.offset > reach || bytes > reach - a.offset)
                return at + "the attribute at " + std::to_string(a.offset) + " runs past the stride";
            if (a.offset % std::min<uint64_t>(4, bytes) != 0)
                return at + "the offset " + std::to_string(a.offset) + " is not aligned";
            if (a.shaderLocation >= l.maxVertexAttributes || a.shaderLocation >= byLocation.size())
                return at + "the location " + std::to_string(a.shaderLocation) + " is not below maxVertexAttributes";
            if (byLocation[a.shaderLocation])
                return at + "the location " + std::to_string(a.shaderLocation) + " is there twice";
            byLocation[a.shaderLocation] = &a;
            slot.lastStride = std::max(slot.lastStride, a.offset + bytes);
            ++attributes;
        }
    }
    if (attributes > l.maxVertexAttributes) return "more attributes than maxVertexAttributes";
    for (const ShaderVariable& in : vertex_.entry->inputs) {
        const VertexAttribute* a = in.location < byLocation.size() ? byLocation[in.location] : nullptr;
        if (!a) return "the vertex shader reads @location(" + std::to_string(in.location) + "), which no buffer gives";
        if (!sameBase(vertexFormatInfo(a->format).type, in.type))
            return "the vertex shader reads @location(" + std::to_string(in.location) + ") as another type than " +
                   std::string(nameOf(a->format));
    }
    return {};
}

std::string GPURenderPipeline::validateDepthStencil() {
    const bool writesFragDepth = desc_.fragment && fragment_.entry->writesFragDepth;
    if (!desc_.depthStencil)
        return writesFragDepth ? "the fragment shader writes frag_depth, and there is no depth buffer" : "";
    const DepthStencilState& ds = *desc_.depthStencil;
    const FormatInfo& f = formatInfo(ds.format);
    if (!device().allows(ds.format) || !(f.hasDepth() || f.hasStencil()))
        return std::string(nameOf(ds.format)) + " is not a depth or stencil format";
    if (writesFragDepth && !f.hasDepth()) return "the fragment shader writes frag_depth, and there is no depth buffer";
    const StencilFaceState plain;
    const bool stencil = !(ds.stencilFront == plain) || !(ds.stencilBack == plain);
    if (f.hasDepth()) {
        if (!ds.depthWriteEnabled) return "depthWriteEnabled is missing";
        const bool failOps = ds.stencilFront.depthFailOp != StencilOperation::Keep ||
                             ds.stencilBack.depthFailOp != StencilOperation::Keep;
        if (ds.depthCompare == CompareFunction::Undefined && (*ds.depthWriteEnabled || failOps))
            return "depthCompare is missing";
    } else {
        if (ds.depthWriteEnabled.value_or(false)) return std::string(f.name) + " has no depth to write";
        if (ds.depthCompare != CompareFunction::Undefined && ds.depthCompare != CompareFunction::Always)
            return std::string(f.name) + " has no depth to compare";
    }
    if (stencil && !f.hasStencil()) return std::string(f.name) + " has no stencil to test";
    const bool triangles = desc_.primitive.topology == PrimitiveTopology::TriangleList ||
                           desc_.primitive.topology == PrimitiveTopology::TriangleStrip;
    if (!triangles && (ds.depthBias != 0 || ds.depthBiasSlopeScale != 0.0f || ds.depthBiasClamp != 0.0f))
        return "a depth bias goes only with triangles";
    if (!std::isfinite(ds.depthBiasSlopeScale) || !std::isfinite(ds.depthBiasClamp))
        return "the depth bias is not finite";
    writesDepth_ = ds.depthWriteEnabled.value_or(false);
    const auto writes = [](const StencilFaceState& s) {
        return s.failOp != StencilOperation::Keep || s.depthFailOp != StencilOperation::Keep ||
               s.passOp != StencilOperation::Keep;
    };
    writesStencil_ = f.hasStencil() && ds.stencilWriteMask != 0 &&
                     ((desc_.primitive.cullMode != CullMode::Front && writes(ds.stencilFront)) ||
                      (desc_.primitive.cullMode != CullMode::Back && writes(ds.stencilBack)));
    targets_.depthStencilFormat = ds.format;
    return {};
}

std::string GPURenderPipeline::validateTargets() {
    const Limits& l = device().limits();
    const MultisampleState& ms = desc_.multisample;
    targets_.sampleCount = ms.count;
    static const std::vector<std::optional<ColorTargetState>> kNoTargets;
    const auto& targets = desc_.fragment ? desc_.fragment->targets : kNoTargets;
    if (targets.size() > l.maxColorAttachments) return "more colour targets than maxColorAttachments";
    uint64_t bytes = 0;
    bool dualSource = false;
    for (size_t i = 0; i < targets.size(); ++i) {
        targets_.colorFormats.push_back(targets[i] ? targets[i]->format : TextureFormat::Undefined);
        if (!targets[i]) continue;
        const ColorTargetState& t = *targets[i];
        const std::string at = "target " + std::to_string(i) + ": ";
        const FormatInfo& f = formatInfo(t.format);
        const uint16_t caps = formatCaps(t.format, device().features());
        if (!f.isColor() || !(caps & FormatCap::Renderable))
            return at + std::string(nameOf(t.format)) + " cannot be drawn to";
        if (ms.count > 1 && !(caps & FormatCap::Multisample))
            return at + std::string(f.name) + " cannot be multisampled";
        if (t.writeMask & ~ColorWrite::All) return at + "the write mask is not a combination of GPUColorWrite";
        bytes = (bytes + f.targetAlignment - 1) / f.targetAlignment * f.targetAlignment + f.targetCost;

        const ShaderVariable* out = nullptr;
        for (const ShaderVariable& v : fragment_.entry->outputs)
            if (v.location == i && v.blendSrc == 0) out = &v;
        if (t.blend) {
            if (!(caps & FormatCap::Blendable)) return at + std::string(f.name) + " cannot be blended";
            for (const BlendComponent* c : {&t.blend->color, &t.blend->alpha}) {
                if ((c->operation == BlendOperation::Min || c->operation == BlendOperation::Max) &&
                    (c->srcFactor != BlendFactor::One || c->dstFactor != BlendFactor::One))
                    return at + "min and max take both factors as one";
                if (usesSrc1(*c)) {
                    if (!device().has(FeatureName::DualSourceBlending))
                        return at + "a src1 factor needs the feature dual-source-blending";
                    dualSource = true;
                }
            }
            if (out && out->components < 4 &&
                (readsSrcAlpha(t.blend->color.srcFactor) || readsSrcAlpha(t.blend->color.dstFactor)))
                return at + "it blends by the source's alpha, and the shader writes none";
        }
        if (!out) {
            if (t.writeMask != 0) return at + "the fragment shader has no @location(" + std::to_string(i) + ")";
            continue;
        }
        if (!sameBase(out->type, formatScalar(t.format)))
            return at + "the shader's output is not of the type of " + std::string(f.name);
        if (out->components < f.channels)
            return at + "the shader's output has fewer components than " + std::string(f.name);
    }
    if (bytes > l.maxColorAttachmentBytesPerSample)
        return "the colour targets take more bytes a sample than maxColorAttachmentBytesPerSample";
    if (dualSource && targets.size() != 1) return "dual source blending has one colour target";
    if (ms.alphaToCoverageEnabled) {
        if (ms.count == 1) return "alphaToCoverageEnabled needs several samples";
        if (!desc_.fragment || targets.empty() || !targets[0] || formatInfo(targets[0]->format).channels < 4)
            return "alphaToCoverageEnabled needs a first target with alpha";
        if (fragment_.entry->writesSampleMask) return "alphaToCoverageEnabled goes not with a sample_mask output";
    }
    targets_.trim();
    if (targets_.colorFormats.empty() && targets_.depthStencilFormat == TextureFormat::Undefined)
        return "it draws to nothing";
    return {};
}

std::string GPURenderPipeline::validateInterStage() const {
    const uint64_t most = device().limits().maxInterStageShaderVariables;
    if (vertex_.entry->outputs.size() > most) return "more inter-stage variables than maxInterStageShaderVariables";
    for (const ShaderVariable& in : fragment_.entry->inputs) {
        const std::string at = "the fragment shader's @location(" + std::to_string(in.location) + ") ";
        if (in.location >= most) return at + "is not below maxInterStageShaderVariables";
        const auto it = std::find_if(vertex_.entry->outputs.begin(), vertex_.entry->outputs.end(),
                                     [&](const ShaderVariable& v) { return v.location == in.location; });
        if (it == vertex_.entry->outputs.end()) return at + "is not an output of the vertex shader";
        if (it->type != in.type || it->components != in.components) return at + "is another type in the vertex shader";
        if (it->interpolation != in.interpolation || it->sampling != in.sampling)
            return at + "is interpolated another way in the vertex shader";
    }
    return {};
}

VkResult GPURenderPipeline::build() {
    const VkPhysicalDeviceFeatures& features = device().context().features();
    VkPipelineShaderStageCreateInfo stages[2]{};
    VkSpecializationInfo specs[2]{};
    vertex_.fill(stages[0], specs[0]);
    if (desc_.fragment) fragment_.fill(stages[1], specs[1]);

    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (uint32_t i = 0; i < desc_.vertex.buffers.size(); ++i) {
        if (!desc_.vertex.buffers[i]) continue;
        const VertexBufferLayout& b = *desc_.vertex.buffers[i];
        bindings.push_back({i, static_cast<uint32_t>(b.arrayStride),
                            b.stepMode == VertexStepMode::Instance ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                   : VK_VERTEX_INPUT_RATE_VERTEX});
        for (const VertexAttribute& a : b.attributes)
            attributes.push_back({a.shaderLocation, i, vertexFormatInfo(a.format).vk, static_cast<uint32_t>(a.offset)});
    }
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(bindings.size());
    vertexInput.pVertexBindingDescriptions = bindings.data();
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributes.size());
    vertexInput.pVertexAttributeDescriptions = attributes.data();

    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = vkTopology(desc_.primitive.topology);
    assembly.primitiveRestartEnable = isStrip() ? VK_TRUE : VK_FALSE;

    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    // The viewport is flipped (its height negative), so a triangle that is
    // counter-clockwise with y up is so on the screen, which is how Vulkan
    // names it too.
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.depthClampEnable = desc_.primitive.unclippedDepth ? VK_TRUE : VK_FALSE;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = desc_.primitive.cullMode == CullMode::Front  ? VK_CULL_MODE_FRONT_BIT
                      : desc_.primitive.cullMode == CullMode::Back ? VK_CULL_MODE_BACK_BIT
                                                                   : VK_CULL_MODE_NONE;
    raster.frontFace =
        desc_.primitive.frontFace == FrontFace::Ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = desc_.multisample.count == 4 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    const VkSampleMask sampleMask = desc_.multisample.mask;
    multisample.pSampleMask = &sampleMask;
    multisample.alphaToCoverageEnable = desc_.multisample.alphaToCoverageEnabled ? VK_TRUE : VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    if (desc_.depthStencil) {
        const DepthStencilState& ds = *desc_.depthStencil;
        const FormatInfo& f = formatInfo(ds.format);
        raster.depthBiasEnable = ds.depthBias != 0 || ds.depthBiasSlopeScale != 0.0f ? VK_TRUE : VK_FALSE;
        raster.depthBiasConstantFactor = static_cast<float>(ds.depthBias);
        raster.depthBiasClamp = features.depthBiasClamp ? ds.depthBiasClamp : 0.0f;
        raster.depthBiasSlopeFactor = ds.depthBiasSlopeScale;
        depth.depthWriteEnable = f.hasDepth() && writesDepth_ ? VK_TRUE : VK_FALSE;
        depth.depthCompareOp = vkCompare(ds.depthCompare);
        depth.depthTestEnable =
            f.hasDepth() && (writesDepth_ || depth.depthCompareOp != VK_COMPARE_OP_ALWAYS) ? VK_TRUE : VK_FALSE;
        const StencilFaceState plain;
        depth.stencilTestEnable =
            f.hasStencil() && (!(ds.stencilFront == plain) || !(ds.stencilBack == plain)) ? VK_TRUE : VK_FALSE;
        const auto face = [&](const StencilFaceState& s) {
            VkStencilOpState out{};
            out.failOp = vkStencilOp(s.failOp);
            out.passOp = vkStencilOp(s.passOp);
            out.depthFailOp = vkStencilOp(s.depthFailOp);
            out.compareOp = vkCompare(s.compare);
            out.compareMask = ds.stencilReadMask;
            out.writeMask = ds.stencilWriteMask;
            return out;
        };
        depth.front = face(ds.stencilFront);
        depth.back = face(ds.stencilBack);
    }

    std::vector<VkPipelineColorBlendAttachmentState> blends;
    std::vector<VkFormat> formats;
    for (size_t i = 0; i < targets_.colorFormats.size(); ++i) {
        VkPipelineColorBlendAttachmentState b{};
        const auto& target = desc_.fragment->targets[i];
        if (target) {
            // GPUColorWrite's bits are VkColorComponentFlagBits'. What the
            // shader does not write is left as it was.
            b.colorWriteMask = target->writeMask;
            if (target->blend) {
                b.blendEnable = VK_TRUE;
                b.srcColorBlendFactor = vkBlendFactor(target->blend->color.srcFactor);
                b.dstColorBlendFactor = vkBlendFactor(target->blend->color.dstFactor);
                b.colorBlendOp = vkBlendOp(target->blend->color.operation);
                b.srcAlphaBlendFactor = vkBlendFactor(target->blend->alpha.srcFactor);
                b.dstAlphaBlendFactor = vkBlendFactor(target->blend->alpha.dstFactor);
                b.alphaBlendOp = vkBlendOp(target->blend->alpha.operation);
            }
        }
        blends.push_back(b);
        formats.push_back(formatInfo(targets_.colorFormats[i]).vk);
    }
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = static_cast<uint32_t>(blends.size());
    blend.pAttachments = blends.data();

    const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                       VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = static_cast<uint32_t>(std::size(dynamics));
    dynamic.pDynamicStates = dynamics;

    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = static_cast<uint32_t>(formats.size());
    rendering.pColorAttachmentFormats = formats.data();
    const FormatInfo& ds = formatInfo(targets_.depthStencilFormat);
    if (targets_.depthStencilFormat != TextureFormat::Undefined) {
        if (ds.hasDepth()) rendering.depthAttachmentFormat = vkDepthFormat_;
        if (ds.hasStencil()) rendering.stencilAttachmentFormat = vkDepthFormat_;
    }

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.flags = render::pipelineStatsFlags();
    info.stageCount = desc_.fragment ? 2 : 1;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout_->vk();
    const VkDevice vk = device().vk();
    const VkResult result =
        vkCreateGraphicsPipelines(vk, device().context().pipelineCache(), 1, &info, nullptr, &pipeline_);
    if (result == VK_SUCCESS) render::logPipelineStats(vk, pipeline_, label());
    return result;
}

} // namespace bro::webgpu
