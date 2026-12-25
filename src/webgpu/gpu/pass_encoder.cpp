// The render, compute and bundle encoders, and what they share.

#include "webgpu/gpu/encoders.h"

#include <algorithm>
#include <cmath>

namespace bro::webgpu {

uint64_t Encoding::nextSerial() {
    static uint64_t s_last = 0;
    return ++s_last;
}

// --------------------------------------------------------------- DebugCommands

DebugCommands::DebugCommands(std::shared_ptr<GPUDevice> dev, const char* kind, std::string label,
                             std::shared_ptr<Encoding> encoding)
    : GPUObject(std::move(dev), kind, std::move(label)), encoding_(std::move(encoding)) {}

void DebugCommands::fail(const char* call, const std::string& why) {
    encoding_->fail(std::string(call) + " in " + describe() + ": " + why);
}

bool DebugCommands::take(const char* call, const std::shared_ptr<GPUObject>& object, const char* what) {
    std::string why;
    if (!device().usable(object.get(), what, why)) {
        fail(call, why);
        return false;
    }
    if (object->takenBy_ != encoding_->serial) {
        encoding_->list.refs.insert(object);
        object->takenBy_ = encoding_->serial;
    }
    return true;
}

void DebugCommands::pushDebugGroup(const std::string& groupLabel) {
    if (!open("pushDebugGroup")) return;
    ++debugDepth_;
    record(cmd::PushLabel{static_cast<uint32_t>(encoding_->list.labels.size())});
    encoding_->list.labels.push_back(groupLabel);
}

void DebugCommands::popDebugGroup() {
    if (!open("popDebugGroup")) return;
    if (debugDepth_ == 0) return fail("popDebugGroup", "no debug group is open");
    --debugDepth_;
    record(cmd::PopLabel{});
}

void DebugCommands::insertDebugMarker(const std::string& markerLabel) {
    if (!open("insertDebugMarker")) return;
    record(cmd::PushLabel{static_cast<uint32_t>(encoding_->list.labels.size())});
    encoding_->list.labels.push_back(markerLabel);
    record(cmd::PopLabel{});
}

// ------------------------------------------------------------- BindingCommands

void BindingCommands::setBindGroup(uint32_t index, const std::shared_ptr<GPUBindGroup>& group,
                                   std::span<const uint32_t> offsets) {
    const char* call = "setBindGroup";
    if (!open(call)) return;
    if (index >= device().limits().maxBindGroups || index >= kMaxBindGroups)
        return fail(call, "the index " + std::to_string(index) + " is not below maxBindGroups");
    groupsChecked_ = false;
    if (!group) {
        if (!offsets.empty()) return fail(call, "dynamic offsets for no group");
        groups_[index] = nullptr;
        groupOffsets_[index].clear();
        record(cmd::SetBindGroup{index, nullptr, 0, 0});
        return;
    }
    if (!take(call, group, "the bind group")) return;
    const auto& dynamics = group->dynamicBindings();
    if (offsets.size() != dynamics.size())
        return fail(call, std::to_string(offsets.size()) + " dynamic offsets for a group with " +
                              std::to_string(dynamics.size()));
    const Limits& l = device().limits();
    for (size_t i = 0; i < offsets.size(); ++i) {
        const GPUBindGroup::DynamicBinding& d = dynamics[i];
        const uint64_t alignment = d.storage ? l.minStorageBufferOffsetAlignment : l.minUniformBufferOffsetAlignment;
        if (offsets[i] % alignment != 0)
            return fail(call, "the dynamic offset " + std::to_string(offsets[i]) + " is not a multiple of " +
                                  std::to_string(alignment));
        if (d.offset + offsets[i] + d.size > d.bufferSize)
            return fail(call, "the dynamic offset " + std::to_string(offsets[i]) + " of binding " +
                                  std::to_string(d.binding) + " runs past the buffer's end");
    }
    groups_[index] = group.get();
    groupOffsets_[index].assign(offsets.begin(), offsets.end());
    const auto first = static_cast<uint32_t>(encoding_->list.offsets.size());
    encoding_->list.offsets.insert(encoding_->list.offsets.end(), offsets.begin(), offsets.end());
    record(cmd::SetBindGroup{index, group.get(), first, static_cast<uint32_t>(offsets.size())});
    groupSet(call, *group);
}

void BindingCommands::resetGroups() {
    std::fill(std::begin(groups_), std::end(groups_), nullptr);
    for (auto& offsets : groupOffsets_) offsets.clear();
    groupsChecked_ = false;
}

std::string BindingCommands::checkGroups(const PipelineBase& pipeline) {
    if (groupsChecked_) return {};
    const GPUPipelineLayout& layout = pipeline.layout();
    const uint32_t count = std::min(layout.groupCount(), kMaxBindGroups);
    bool stores = false;
    for (uint32_t i = 0; i < count; ++i) {
        const GPUBindGroupLayout* wanted = layout.group(i).get();
        if (!wanted || wanted->entries().empty()) continue;
        if (!groups_[i]) return "the pipeline uses bind group " + std::to_string(i) + ", and none is set";
        if (!groups_[i]->layout().equivalent(*wanted))
            return groups_[i]->describe() + " is not of the pipeline's layout for group " + std::to_string(i);
        for (const auto& b : groups_[i]->bufferUses()) stores |= b.use == Use::Storage;
        for (const auto& t : groups_[i]->textureUses()) stores |= t.use == Use::Storage;
    }
    for (const PipelineBase::MinimumSize& m : pipeline.minimumSizes()) {
        const uint64_t bound = m.group < count && groups_[m.group] ? groups_[m.group]->boundSize(m.binding) : 0;
        if (bound < m.size)
            return "group " + std::to_string(m.group) + " binding " + std::to_string(m.binding) + " has " +
                   std::to_string(bound) + " bytes, the shader needs " + std::to_string(m.size);
    }
    if (stores) {
        // What one binding writes, no other binding may reach.
        struct BufferPart { const GPUBuffer* buffer; uint64_t begin, end; bool write; };
        struct TexturePart { const GPUTexture* texture; SubresourceRange range; bool write; };
        std::vector<BufferPart> buffers;
        std::vector<TexturePart> textures;
        for (uint32_t i = 0; i < count; ++i) {
            if (!groups_[i] || !layout.group(i) || layout.group(i)->entries().empty()) continue;
            for (const auto& b : groups_[i]->bufferUses()) {
                const uint64_t moved = b.dynamic >= 0 ? groupOffsets_[i][static_cast<size_t>(b.dynamic)] : 0;
                const BufferPart part{b.buffer.get(), b.offset + moved, b.offset + moved + b.size,
                                      b.use == Use::Storage};
                for (const BufferPart& o : buffers)
                    if (o.buffer == part.buffer && (o.write || part.write) && o.begin < part.end && part.begin < o.end)
                        return "two bindings overlap in " + b.buffer->describe() + ", and one writes it";
                buffers.push_back(part);
            }
            for (const auto& t : groups_[i]->textureUses()) {
                const TexturePart part{&t.view->texture(), t.view->range(), t.use == Use::Storage};
                for (const TexturePart& o : textures)
                    if (o.texture == part.texture && (o.write || part.write) &&
                        o.range.baseMip < part.range.baseMip + part.range.mips &&
                        part.range.baseMip < o.range.baseMip + o.range.mips &&
                        o.range.baseLayer < part.range.baseLayer + part.range.layers &&
                        part.range.baseLayer < o.range.baseLayer + o.range.layers)
                        return "two bindings overlap in " + part.texture->describe() + ", and one writes it";
                textures.push_back(part);
            }
        }
    }
    groupsChecked_ = true;
    return {};
}

// -------------------------------------------------------------- RenderCommands

void RenderCommands::conflict(const char* call, const GPUObject& object) {
    fail(call, object.describe() + " is written in this pass, and used another way too");
}

void RenderCommands::groupSet(const char* call, GPUBindGroup& group) {
    if (!scope().add(group)) conflict(call, group);
}

void RenderCommands::resetState() {
    resetGroups();
    pipeline_ = nullptr;
    std::fill(std::begin(vertices_), std::end(vertices_), Bound{});
    index_ = {};
    indexFormat_ = IndexFormat::Undefined;
}

void RenderCommands::setPipeline(const std::shared_ptr<GPURenderPipeline>& pipeline) {
    const char* call = "setPipeline";
    if (!open(call) || !take(call, pipeline, "the pipeline")) return;
    if (!(pipeline->targets() == targets_))
        return fail(call, pipeline->describe() + " does not draw to this pass's formats and sample count");
    if (pipeline->writesDepth() && depthReadOnly_) return fail(call, pipeline->describe() + " writes a read-only depth");
    if (pipeline->writesStencil() && stencilReadOnly_)
        return fail(call, pipeline->describe() + " writes a read-only stencil");
    if (pipeline_ != pipeline.get()) groupsChecked_ = false;
    pipeline_ = pipeline.get();
    record(cmd::SetRenderPipeline{pipeline_});
}

void RenderCommands::setIndexBuffer(const std::shared_ptr<GPUBuffer>& buffer, IndexFormat format, uint64_t offset,
                                    std::optional<uint64_t> size) {
    const char* call = "setIndexBuffer";
    if (!open(call) || !take(call, buffer, "the buffer")) return;
    if (!(buffer->usage() & BufferUsage::Index)) return fail(call, buffer->describe() + " was made without INDEX");
    if (format == IndexFormat::Undefined) return fail(call, "it has no format");
    if (offset % (format == IndexFormat::Uint16 ? 2 : 4) != 0) return fail(call, "the offset is not a whole index");
    if (offset > buffer->size() || size.value_or(0) > buffer->size() - offset)
        return fail(call, "it runs past the buffer's end");
    if (!scope().add(*buffer, Use::Input, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT))
        return conflict(call, *buffer);
    index_ = {buffer.get(), size.value_or(buffer->size() - offset)};
    indexFormat_ = format;
    record(cmd::SetIndexBuffer{buffer.get(), format, offset});
}

void RenderCommands::setVertexBuffer(uint32_t slot, const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset,
                                     std::optional<uint64_t> size) {
    const char* call = "setVertexBuffer";
    if (!open(call)) return;
    if (slot >= device().limits().maxVertexBuffers || slot >= kMaxVertexBuffers)
        return fail(call, "the slot " + std::to_string(slot) + " is not below maxVertexBuffers");
    if (!buffer) {
        if (offset != 0 || size.value_or(0) != 0) return fail(call, "an offset or a size for no buffer");
        vertices_[slot] = {};
        record(cmd::SetVertexBuffer{slot, nullptr, 0, 0});
        return;
    }
    if (!take(call, buffer, "the buffer")) return;
    if (!(buffer->usage() & BufferUsage::Vertex)) return fail(call, buffer->describe() + " was made without VERTEX");
    if (offset % 4 != 0) return fail(call, "the offset is not a multiple of 4");
    if (offset > buffer->size() || size.value_or(0) > buffer->size() - offset)
        return fail(call, "it runs past the buffer's end");
    if (!scope().add(*buffer, Use::Input, VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
                     VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT))
        return conflict(call, *buffer);
    const uint64_t bytes = size.value_or(buffer->size() - offset);
    vertices_[slot] = {buffer.get(), bytes};
    record(cmd::SetVertexBuffer{slot, buffer.get(), offset, bytes});
}

bool RenderCommands::checkDraw(const char* call, bool indexed) {
    if (!open(call)) return false;
    if (!pipeline_) {
        fail(call, "no pipeline is set");
        return false;
    }
    if (std::string why = checkGroups(*pipeline_); !why.empty()) {
        fail(call, why);
        return false;
    }
    const auto& slots = pipeline_->vertexSlots();
    for (size_t i = 0; i < slots.size() && i < kMaxVertexBuffers; ++i)
        if (slots[i].used && !vertices_[i].buffer) {
            fail(call, "the pipeline uses vertex buffer " + std::to_string(i) + ", and none is set");
            return false;
        }
    if (indexed) {
        if (!index_.buffer) {
            fail(call, "no index buffer is set");
            return false;
        }
        if (pipeline_->isStrip() && pipeline_->stripIndexFormat() != indexFormat_) {
            fail(call, "the index buffer's format is not the pipeline's stripIndexFormat");
            return false;
        }
    }
    ++drawCount_;
    return true;
}

bool RenderCommands::checkReach(const char* call, std::optional<uint64_t> vertices, uint64_t instances) {
    const auto& slots = pipeline_->vertexSlots();
    for (size_t i = 0; i < slots.size() && i < kMaxVertexBuffers; ++i) {
        const GPURenderPipeline::VertexSlot& s = slots[i];
        if (!s.used || (s.stepMode == VertexStepMode::Vertex && !vertices)) continue;
        const uint64_t strides = s.stepMode == VertexStepMode::Vertex ? *vertices : instances;
        // (Strides are below 2^14 and counts below 2^33: no overflow.)
        if (strides != 0 && (strides - 1) * s.stride + s.lastStride > vertices_[i].size) {
            fail(call, "it reads past the end of vertex buffer " + std::to_string(i));
            return false;
        }
    }
    return true;
}

void RenderCommands::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
    if (!checkDraw("draw", false) ||
        !checkReach("draw", uint64_t{firstVertex} + vertexCount, uint64_t{firstInstance} + instanceCount))
        return;
    if (vertexCount != 0 && instanceCount != 0)
        record(cmd::Draw{vertexCount, instanceCount, firstVertex, firstInstance});
}

void RenderCommands::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex,
                                 uint32_t firstInstance) {
    if (!checkDraw("drawIndexed", true)) return;
    const uint64_t bytes = (uint64_t{firstIndex} + indexCount) * (indexFormat_ == IndexFormat::Uint16 ? 2 : 4);
    if (bytes > index_.size) return fail("drawIndexed", "it reads past the end of the index buffer");
    if (!checkReach("drawIndexed", std::nullopt, uint64_t{firstInstance} + instanceCount)) return;
    if (indexCount != 0 && instanceCount != 0)
        record(cmd::DrawIndexed{indexCount, instanceCount, firstIndex, baseVertex, firstInstance});
}

void RenderCommands::indirect(const char* call, const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset,
                              bool indexed) {
    if (!checkDraw(call, indexed) || !take(call, buffer, "the indirect buffer")) return;
    if (!(buffer->usage() & BufferUsage::Indirect)) return fail(call, buffer->describe() + " was made without INDIRECT");
    if (offset % 4 != 0) return fail(call, "the offset is not a multiple of 4");
    const uint64_t bytes = indexed ? 20 : 16;
    if (offset > buffer->size() || bytes > buffer->size() - offset) return fail(call, "it runs past the buffer's end");
    if (!scope().add(*buffer, Use::Input, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT))
        return conflict(call, *buffer);
    const uint64_t indices = indexed ? index_.size / (indexFormat_ == IndexFormat::Uint16 ? 2 : 4) : 0;
    record(cmd::DrawIndirect{static_cast<uint32_t>(encoding_->list.indirect.size())});
    encoding_->list.indirect.push_back(
        {buffer.get(), offset, indexed, static_cast<uint32_t>(std::min<uint64_t>(indices, 0xFFFFFFFFu))});
}

void RenderCommands::drawIndirect(const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset) {
    indirect("drawIndirect", buffer, offset, false);
}

void RenderCommands::drawIndexedIndirect(const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset) {
    indirect("drawIndexedIndirect", buffer, offset, true);
}

// -------------------------------------------------------- GPURenderPassEncoder

GPURenderPassEncoder::GPURenderPassEncoder(std::shared_ptr<GPUDevice> dev, std::shared_ptr<Encoding> encoding,
                                           std::shared_ptr<RenderPass> pass, bool isValid)
    : RenderCommands(std::move(dev), "RenderPassEncoder", pass->desc.label, std::move(encoding)),
      pass_(std::move(pass)) {
    targets_ = pass_->targets;
    if (const auto& d = pass_->desc.depthStencilAttachment) {
        depthReadOnly_ = d->depthReadOnly;
        stencilReadOnly_ = d->stencilReadOnly;
    }
    setValid(isValid);
}

bool GPURenderPassEncoder::open(const char* call) {
    if (device().lost()) return false;
    if (ended_ || encoding_->state == Encoding::State::Ended) {
        device().validationError(std::string(call) + ": " + describe() + " has ended");
        return false;
    }
    return valid();
}

void GPURenderPassEncoder::setViewport(float x, float y, float width, float height, float minDepth, float maxDepth) {
    const char* call = "setViewport";
    if (!open(call)) return;
    const float most = static_cast<float>(device().limits().maxTextureDimension2D);
    if (!(width >= 0.0f && height >= 0.0f && width <= most && height <= most))
        return fail(call, "the size is negative or more than maxTextureDimension2D");
    if (!(x >= -2.0f * most && y >= -2.0f * most && x + width <= 2.0f * most - 1.0f &&
          y + height <= 2.0f * most - 1.0f))
        return fail(call, "it is too far out");
    if (!(minDepth >= 0.0f && minDepth <= 1.0f && maxDepth >= 0.0f && maxDepth <= 1.0f && minDepth <= maxDepth))
        return fail(call, "the depths are not within 0 and 1, the least first");
    record(cmd::SetViewport{x, y, width, height, minDepth, maxDepth});
}

void GPURenderPassEncoder::setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    if (!open("setScissorRect")) return;
    if (uint64_t{x} + width > pass_->width || uint64_t{y} + height > pass_->height)
        return fail("setScissorRect", "it is not within the attachments");
    record(cmd::SetScissor{x, y, width, height});
}

void GPURenderPassEncoder::setBlendConstant(const Color& c) {
    if (!open("setBlendConstant")) return;
    record(cmd::SetBlendConstant{{static_cast<float>(c.r), static_cast<float>(c.g), static_cast<float>(c.b),
                                  static_cast<float>(c.a)}});
}

void GPURenderPassEncoder::setStencilReference(uint32_t reference) {
    if (open("setStencilReference")) record(cmd::SetStencilReference{reference});
}

void GPURenderPassEncoder::beginOcclusionQuery(uint32_t index) {
    const char* call = "beginOcclusionQuery";
    if (!open(call)) return;
    const GPUQuerySet* set = pass_->desc.occlusionQuerySet.get();
    if (!set) return fail(call, "the pass has no occlusionQuerySet");
    if (index >= set->count()) return fail(call, set->describe() + " has no query " + std::to_string(index));
    if (querying_) return fail(call, "a query is open");
    if (std::find(pass_->occlusionQueries.begin(), pass_->occlusionQueries.end(), index) !=
        pass_->occlusionQueries.end())
        return fail(call, "the pass has written the query " + std::to_string(index) + " already");
    querying_ = true;
    pass_->occlusionQueries.push_back(index);
    record(cmd::BeginOcclusionQuery{index});
}

void GPURenderPassEncoder::endOcclusionQuery() {
    if (!open("endOcclusionQuery")) return;
    if (!querying_) return fail("endOcclusionQuery", "no query is open");
    querying_ = false;
    record(cmd::EndOcclusionQuery{});
}

void GPURenderPassEncoder::executeBundles(const std::vector<std::shared_ptr<GPURenderBundle>>& bundles) {
    const char* call = "executeBundles";
    if (!open(call)) return;
    for (const auto& bundle : bundles) {
        if (!take(call, bundle, "a bundle")) return;
        if (!(bundle->targets() == targets_))
            return fail(call, bundle->describe() + " is not for this pass's formats and sample count");
        if ((depthReadOnly_ && !bundle->depthReadOnly()) || (stencilReadOnly_ && !bundle->stencilReadOnly()))
            return fail(call, bundle->describe() + " may write what this pass only reads");
        if (!scope().add(bundle->scope())) return conflict(call, *bundle);
        drawCount_ += bundle->drawCount();
        std::vector<IndirectDraw>& indirect = encoding_->list.indirect;
        record(cmd::ExecuteBundle{bundle.get(), static_cast<uint32_t>(indirect.size())});
        indirect.insert(indirect.end(), bundle->list().indirect.begin(), bundle->list().indirect.end());
    }
    resetState();
}

void GPURenderPassEncoder::end() {
    if (device().lost()) return;
    if (ended_ || encoding_->state == Encoding::State::Ended) {
        device().validationError("end: " + describe() + " has ended");
        return;
    }
    ended_ = true;
    if (querying_) fail("end", "an occlusion query is open");
    if (debugDepth_ != 0) fail("end", "a debug group is open");
    if (drawCount_ > pass_->desc.maxDrawCount) fail("end", "more draws than maxDrawCount");
    encoding_->state = Encoding::State::Open;
    encoding_->list.use(pass_->scope);
    pass_->indirectCount = static_cast<uint32_t>(encoding_->list.indirect.size()) - pass_->firstIndirect;
    record(cmd::EndRenderPass{});
}

// ------------------------------------------------------- GPUComputePassEncoder

GPUComputePassEncoder::GPUComputePassEncoder(std::shared_ptr<GPUDevice> dev, std::shared_ptr<Encoding> encoding,
                                             std::string label, bool isValid)
    : BindingCommands(std::move(dev), "ComputePassEncoder", std::move(label), std::move(encoding)) {
    setValid(isValid);
}

bool GPUComputePassEncoder::open(const char* call) {
    if (device().lost()) return false;
    if (ended_ || encoding_->state == Encoding::State::Ended) {
        device().validationError(std::string(call) + ": " + describe() + " has ended");
        return false;
    }
    return valid();
}

void GPUComputePassEncoder::setPipeline(const std::shared_ptr<GPUComputePipeline>& pipeline) {
    if (!open("setPipeline") || !take("setPipeline", pipeline, "the pipeline")) return;
    if (pipeline_ != pipeline.get()) groupsChecked_ = false;
    pipeline_ = pipeline.get();
    record(cmd::SetComputePipeline{pipeline_});
}

std::shared_ptr<const UsageScope> GPUComputePassEncoder::dispatchScope(const char* call, GPUBuffer* indirect) {
    if (!pipeline_) {
        fail(call, "no pipeline is set");
        return nullptr;
    }
    if (groupsChecked_ && scope_ && !indirect) return scope_;
    if (std::string why = checkGroups(*pipeline_); !why.empty()) {
        fail(call, why);
        return nullptr;
    }
    auto scope = std::make_shared<UsageScope>();
    const GPUPipelineLayout& layout = pipeline_->layout();
    for (uint32_t i = 0; i < layout.groupCount() && i < kMaxBindGroups; ++i)
        if (groups_[i] && layout.group(i) && !layout.group(i)->entries().empty() && !scope->add(*groups_[i])) {
            fail(call, groups_[i]->describe() + " uses what the dispatch writes, or the other way round");
            return nullptr;
        }
    if (indirect && !scope->add(*indirect, Use::Input, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                                VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT)) {
        fail(call, indirect->describe() + " is written by the dispatch that reads it");
        return nullptr;
    }
    encoding_->list.use(*scope);
    // (An indirect dispatch's has the buffer in it: not kept for others.)
    scope_ = indirect ? nullptr : scope;
    return scope;
}

void GPUComputePassEncoder::dispatchWorkgroups(uint32_t x, uint32_t y, uint32_t z) {
    const char* call = "dispatchWorkgroups";
    if (!open(call)) return;
    auto scope = dispatchScope(call, nullptr);
    if (!scope) return;
    const uint64_t most = device().limits().maxComputeWorkgroupsPerDimension;
    if (x > most || y > most || z > most) return fail(call, "more workgroups than maxComputeWorkgroupsPerDimension");
    if (x != 0 && y != 0 && z != 0) record(cmd::Dispatch{x, y, z, std::move(scope)});
}

void GPUComputePassEncoder::dispatchWorkgroupsIndirect(const std::shared_ptr<GPUBuffer>& buffer, uint64_t offset) {
    const char* call = "dispatchWorkgroupsIndirect";
    if (!open(call) || !take(call, buffer, "the indirect buffer")) return;
    if (!(buffer->usage() & BufferUsage::Indirect)) return fail(call, buffer->describe() + " was made without INDIRECT");
    if (offset % 4 != 0) return fail(call, "the offset is not a multiple of 4");
    if (offset > buffer->size() || 12 > buffer->size() - offset) return fail(call, "it runs past the buffer's end");
    if (auto scope = dispatchScope(call, buffer.get()))
        record(cmd::DispatchIndirect{buffer.get(), offset, std::move(scope)});
}

void GPUComputePassEncoder::end() {
    if (device().lost()) return;
    if (ended_ || encoding_->state == Encoding::State::Ended) {
        device().validationError("end: " + describe() + " has ended");
        return;
    }
    ended_ = true;
    if (debugDepth_ != 0) fail("end", "a debug group is open");
    encoding_->state = Encoding::State::Open;
    record(cmd::EndComputePass{});
}

// ------------------------------------------------------ GPURenderBundleEncoder

GPURenderBundleEncoder::GPURenderBundleEncoder(std::shared_ptr<GPUDevice> dev, const RenderBundleEncoderDescriptor& d)
    : RenderCommands(std::move(dev), "RenderBundleEncoder", d.label, std::make_shared<Encoding>()) {
    targets_.colorFormats = d.colorFormats;
    targets_.depthStencilFormat = d.depthStencilFormat;
    targets_.sampleCount = d.sampleCount;
    targets_.trim();
    depthReadOnly_ = d.depthReadOnly;
    stencilReadOnly_ = d.stencilReadOnly;
    if (device().lost()) return;

    std::string why;
    const Limits& l = device().limits();
    uint64_t bytes = 0;
    if (d.colorFormats.size() > l.maxColorAttachments) why = "more colour formats than maxColorAttachments";
    for (TextureFormat format : targets_.colorFormats) {
        if (format == TextureFormat::Undefined) continue;
        const FormatInfo& f = formatInfo(format);
        if (!f.isColor() || !device().allows(format) ||
            !(formatCaps(format, device().features()) & FormatCap::Renderable)) {
            why = std::string(f.name) + " cannot be drawn to";
            break;
        }
        bytes = (bytes + f.targetAlignment - 1) / f.targetAlignment * f.targetAlignment + f.targetCost;
    }
    if (why.empty() && bytes > l.maxColorAttachmentBytesPerSample)
        why = "the colour formats take more bytes a sample than maxColorAttachmentBytesPerSample";
    if (why.empty() && d.depthStencilFormat != TextureFormat::Undefined &&
        (formatInfo(d.depthStencilFormat).isColor() || !device().allows(d.depthStencilFormat)))
        why = std::string(nameOf(d.depthStencilFormat)) + " is not a depth or stencil format";
    if (why.empty() && d.sampleCount != 1 && d.sampleCount != 4) why = "the sample count is neither 1 nor 4";
    if (why.empty() && targets_.colorFormats.empty() && d.depthStencilFormat == TextureFormat::Undefined)
        why = "it draws to nothing";
    if (!why.empty()) {
        device().validationError("createRenderBundleEncoder: " + describe() + ": " + why);
        return;
    }
    setValid(true);
}

bool GPURenderBundleEncoder::open(const char* call) {
    if (device().lost()) return false;
    if (encoding_->state == Encoding::State::Ended) {
        device().validationError(std::string(call) + ": " + describe() + " is finished");
        return false;
    }
    return valid();
}

std::shared_ptr<GPURenderBundle> GPURenderBundleEncoder::finish(const std::string& label) {
    std::string why;
    if (encoding_->state == Encoding::State::Ended) why = "it is finished already";
    else if (!valid()) why = "it is invalid";
    else if (!encoding_->error.empty()) why = encoding_->error;
    else if (debugDepth_ != 0) why = "a debug group is still open";
    encoding_->state = Encoding::State::Ended;
    const bool good = why.empty() && !device().lost();
    if (!why.empty()) device().validationError("finish: " + describe() + ": " + why);
    return std::make_shared<GPURenderBundle>(device().shared_from_this(), label,
                                             good ? std::move(encoding_->list) : CommandList{},
                                             good ? std::move(scope_) : UsageScope{}, targets_, depthReadOnly_,
                                             stencilReadOnly_, drawCount_, good);
}

} // namespace bro::webgpu
