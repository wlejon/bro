// Clears the write masks only partly allow: a color mask that leaves some
// channels out, or a stencil write mask with some bits clear. Attachment
// clears write whole texels, so these are a draw of one triangle over the
// pass under the masks, with the clear value as its output. The fragment
// shader is generated per pass layout (an output of each written
// attachment's kind) and cached.

#include "webgl/vulkan/webgl_vk_context.h"
#include "webgl/vulkan/webgl_vk_formats.h"
#include "util/log.h"

#include <brass/target/spirv/spirv_ir.hpp>

#include <cstring>
#include <utility>

namespace bro::webgl::vk {

namespace {

// What both stages read: the clear value's raw bits (each written
// attachment's output reinterprets them as its kind) and the clear depth.
struct ClearPush {
    uint32_t color[4];
    float depth;
};

using brass::spirv::Id;
using brass::spirv::Inst;

VkShaderModule shaderModule(VkDevice device, const brass::spirv::Module& m) {
    const std::vector<uint32_t> spirv = brass::spirv::write(m);
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = spirv.size() * sizeof(uint32_t);
    info.pCode = spirv.data();
    VkShaderModule module = VK_NULL_HANDLE;
    vkCreateShaderModule(device, &info, nullptr, &module);
    return module;
}

// One of the two stages: a main without calls or branches, and ClearPush.
struct ClearStage {
    brass::spirv::Module m;
    Id f32 = 0, u32 = 0, s32 = 0;
    Id push = 0;
    std::vector<Id> interface;
    std::vector<Inst> code;

    ClearStage() {
        m.add_capability(spv::CapabilityShader);
        f32 = m.t_float(32);
        u32 = m.t_int(32);
        s32 = m.t_int(32, 1);
        const Id block = m.t_struct({m.t_vector(u32, 4), f32});
        m.decorate(block, spv::DecorationBlock);
        m.member_decorate(block, 0, spv::DecorationOffset, {offsetof(ClearPush, color)});
        m.member_decorate(block, 1, spv::DecorationOffset, {offsetof(ClearPush, depth)});
        push = global(block, spv::StorageClassPushConstant);
    }
    Id global(Id type, spv::StorageClass storage) {
        const Id v = m.variable(m.t_pointer(storage, type), storage);
        interface.push_back(v);
        return v;
    }
    Id emit(spv::Op op, Id type, std::initializer_list<Id> ids) {
        Inst i(op, type, m.new_id());
        for (const Id id : ids) i.id(id);
        code.push_back(i);
        return i.result;
    }
    void store(Id to, Id value) { code.push_back(Inst(spv::OpStore).id(to).id(value)); }
    Id pushed(uint32_t member, Id type) {
        return emit(spv::OpLoad, type, {emit(spv::OpAccessChain, m.t_pointer(spv::StorageClassPushConstant, type), {push, m.c_u32(member)})});
    }
    VkShaderModule finish(VkDevice device, spv::ExecutionModel stage) {
        const Id none = m.t_void();
        code.push_back(Inst(spv::OpReturn));
        auto& main = m.add_function("main", none, m.t_function(none, {}));
        main.blocks.push_back({m.new_id(), std::move(code)});
        const Id id = main.id;
        m.add_entry_point(stage, id, "main", interface);
        if (stage == spv::ExecutionModelFragment) m.add_execution_mode(id, spv::ExecutionModeOriginUpperLeft, {});
        return shaderModule(device, m);
    }
};

} // namespace

// The fragment shader writing the clear value to the attachments in
// `colorMask` (bits of pass color indices), each as its format's kind.
VkShaderModule WebGLVkContext::maskedClearShader(uint32_t colorMask) {
    std::string key;
    std::vector<std::pair<uint32_t, char>> outputs;
    for (uint32_t i = 0; i < pass_.colorCount; ++i) {
        if (!(colorMask & (1u << i)) || !pass_.color[i]) continue;
        const VkFormat format = pass_.color[i].format;
        const char kind = !isIntegerFormat(format) ? 'f' : isSignedIntegerFormat(format) ? 'i' : 'u';
        key += std::to_string(i) + kind;
        outputs.emplace_back(i, kind);
    }
    auto it = maskedClear_.fragments.find(key);
    if (it != maskedClear_.fragments.end()) return it->second;
    ClearStage s;
    const Id bits = outputs.empty() ? 0 : s.pushed(0, s.m.t_vector(s.u32, 4));
    for (const auto& [location, kind] : outputs) {
        const Id type = s.m.t_vector(kind == 'f' ? s.f32 : kind == 'i' ? s.s32 : s.u32, 4);
        const Id out = s.global(type, spv::StorageClassOutput);
        s.m.decorate(out, spv::DecorationLocation, {location});
        s.store(out, kind == 'u' ? bits : s.emit(spv::OpBitcast, type, {bits}));
    }
    VkShaderModule module = s.finish(context_.device(), spv::ExecutionModelFragment);
    if (module != VK_NULL_HANDLE) maskedClear_.fragments.emplace(key, module);
    return module;
}

bool WebGLVkContext::maskedClearResources() {
    VkDevice dev = context_.device();
    if (maskedClear_.layout == VK_NULL_HANDLE) {
        VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ClearPush)};
        VkPipelineLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(dev, &info, nullptr, &maskedClear_.layout) != VK_SUCCESS) return false;
    }
    if (maskedClear_.vertex == VK_NULL_HANDLE) {
        // One triangle covering the target, at the clear depth.
        ClearStage s;
        const Id index = s.global(s.u32, spv::StorageClassInput);
        s.m.decorate(index, spv::DecorationBuiltIn, {spv::BuiltInVertexIndex});
        const Id position = s.global(s.m.t_vector(s.f32, 4), spv::StorageClassOutput);
        s.m.decorate(position, spv::DecorationBuiltIn, {spv::BuiltInPosition});
        const Id i = s.emit(spv::OpLoad, s.u32, {index}), one = s.m.c_u32(1), two = s.m.c_u32(2);
        // -1 or 3, by a bit of the index.
        const auto corner = [&](Id bit) {
            const Id twice = s.emit(spv::OpConvertUToF, s.f32, {s.emit(spv::OpIMul, s.u32, {bit, two})});
            return s.emit(spv::OpFSub, s.f32, {twice, s.m.c_f32(1.0f)});
        };
        const Id x = corner(s.emit(spv::OpBitwiseAnd, s.u32, {s.emit(spv::OpShiftLeftLogical, s.u32, {i, one}), two}));
        const Id y = corner(s.emit(spv::OpBitwiseAnd, s.u32, {i, two}));
        s.store(position, s.emit(spv::OpCompositeConstruct, s.m.t_vector(s.f32, 4), {x, y, s.pushed(1, s.f32), s.m.c_f32(1.0f)}));
        maskedClear_.vertex = s.finish(dev, spv::ExecutionModelVertex);
    }
    return maskedClear_.vertex != VK_NULL_HANDLE;
}

void WebGLVkContext::destroyMaskedClear() {
    VkDevice dev = context_.device();
    for (auto& [key, module] : maskedClear_.fragments) vkDestroyShaderModule(dev, module, nullptr);
    if (maskedClear_.vertex != VK_NULL_HANDLE) vkDestroyShaderModule(dev, maskedClear_.vertex, nullptr);
    if (maskedClear_.layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(dev, maskedClear_.layout, nullptr);
    maskedClear_ = MaskedClear{};
}

// Clear the color attachments in `colorMask` to `color` (raw bits) under the
// color mask, and/or the stencil buffer to `stencil` under the front stencil
// write mask, inside the open pass and the scissor box.
void WebGLVkContext::clearMasked(uint32_t colorMask, const uint32_t color[4], bool stencil, int32_t stencilValue) {
    if (!colorMask && !stencil) return;
    if (!maskedClearResources()) return;
    VkShaderModule frag = maskedClearShader(colorMask);
    if (frag == VK_NULL_HANDLE) return;

    PipelineKey key{};
    key.vertShader = maskedClear_.vertex;
    key.fragShader = frag;
    key.cullFaceEnable = VK_FALSE;
    key.depthTestEnable = VK_FALSE;
    key.depthWriteEnable = VK_FALSE;
    key.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    key.stencilTestEnable = stencil ? VK_TRUE : VK_FALSE;
    const VkStencilOpState replace{VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE,
                                   VK_COMPARE_OP_ALWAYS,  0xFF, stencilWriteMaskFront_ & 0xFF,
                                   static_cast<uint32_t>(stencilValue)};
    key.stencilFront = replace;
    key.stencilBack = replace;
    key.blendEnable = VK_FALSE;
    key.colorWriteMask = 0;
    if (colorMask_[0]) key.colorWriteMask |= VK_COLOR_COMPONENT_R_BIT;
    if (colorMask_[1]) key.colorWriteMask |= VK_COLOR_COMPONENT_G_BIT;
    if (colorMask_[2]) key.colorWriteMask |= VK_COLOR_COMPONENT_B_BIT;
    if (colorMask_[3]) key.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    key.colorAttachmentCount = pass_.colorCount;
    for (uint32_t i = 0; i < 8; ++i) {
        key.colorAttachmentFormats[i] =
            i < pass_.colorCount && pass_.color[i] ? pass_.color[i].format : VK_FORMAT_UNDEFINED;
        if (i < pass_.colorCount && !(colorMask & (1u << i))) key.unwrittenMask |= static_cast<uint8_t>(1u << i);
        if (i < pass_.colorCount && pass_.color[i].alphaOne) key.alphaOneMask |= static_cast<uint8_t>(1u << i);
    }
    key.depthAttachmentFormat = pass_.depth ? pass_.depth.format : VK_FORMAT_UNDEFINED;
    key.stencilAttachmentFormat = pass_.stencil ? pass_.stencil.format : VK_FORMAT_UNDEFINED;
    key.samples = pass_.samples;

    VkPipeline pipeline = pipelineCache_.getOrCreatePipeline(key, maskedClear_.layout);
    if (pipeline == VK_NULL_HANDLE) return;
    // GL clears are not samples an occlusion query counts: draw in a pass
    // of its own without the query's slot.
    const bool suspend = openQuerySlot_ >= 0;
    if (suspend) {
        occlusionSuspended_ = true;
        endRendering();
        beginRendering();
        occlusionSuspended_ = false;
        if (!inRenderPass_) return;
    }
    VkCommandBuffer cmd = commands();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    ClearPush push{};
    std::memcpy(push.color, color, sizeof(push.color));
    vkCmdPushConstants(cmd, maskedClear_.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);
    setDynamicState(cmd, pass_.extent, false);
    // The whole target, whatever the GL viewport (clears ignore it).
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(pass_.extent.width),
                        static_cast<float>(pass_.extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    resetPassBindingState();
    if (suspend) endRendering();
}

} // namespace bro::webgl::vk
