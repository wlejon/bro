// Transform feedback. Vulkan core has none (VK_EXT_transform_feedback is not
// on every device — MoltenVK lacks it), so a capturing program's vertex
// stage stores its varyings itself: the linker gives it a main that writes
// each captured vertex's record into the bound buffers, bound as storage
// buffers (kFeedbackBinding). ES 3.0 only captures drawArrays* in the
// primitive mode transform feedback began with, so the record of a vertex is
// its index in the draw: records already written + instance * vertices per
// instance + (vertex index - first), and only whole primitives are kept.
//
// A buffer the GPU wrote is newer than its CPU copy; the copy is read back
// before anything reads it (syncShadow).

#include "webgl/vulkan/webgl_vk_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>

namespace bro::webgl::vk {

namespace {

uint32_t primitiveVertices(GLenum mode) {
    return mode == GL_TRIANGLES ? 3 : mode == GL_LINES ? 2 : 1;
}

} // namespace

bool WebGLVkContext::transformFeedbackSupported() const {
    return caps_->transformFeedback;
}

GLuint WebGLVkContext::createTransformFeedback(GLuint id) {
    if (!transformFeedbackSupported()) return 0;
    feedbacks_[id] = FeedbackObject{};
    return id;
}

void WebGLVkContext::deleteTransformFeedback(GLuint id) {
    auto it = id != 0 ? feedbacks_.find(id) : feedbacks_.end();
    if (it == feedbacks_.end()) return;
    if (it->second.active) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    if (boundFeedback_ == id) boundFeedback_ = 0;
    for (IndexedBuffer& b : it->second.buffers) nameBuffer(b.buffer, 0);
    feedbacks_.erase(it);
    ++feedbackEraseSerial_;
}

GLboolean WebGLVkContext::isTransformFeedback(GLuint id) const {
    auto it = id != 0 ? feedbacks_.find(id) : feedbacks_.end();
    return it != feedbacks_.end() && it->second.everBound ? GL_TRUE : GL_FALSE;
}

void WebGLVkContext::bindTransformFeedback(GLenum target, GLuint id) {
    if (target != GL_TRANSFORM_FEEDBACK) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    const FeedbackObject& current = feedbacks_[boundFeedback_];
    auto it = feedbacks_.find(id);
    if ((current.active && !current.paused) || it == feedbacks_.end()) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    it->second.everBound = true;
    boundFeedback_ = id;
}

const FeedbackObject* WebGLVkContext::boundFeedbackObject() const {
    if (boundFeedbackCacheSerial_ != feedbackEraseSerial_ || boundFeedbackCacheId_ != boundFeedback_) {
        // Only a found entry is remembered: operator[] elsewhere can insert
        // the missing one without erasing anything.
        auto it = feedbacks_.find(boundFeedback_);
        if (it == feedbacks_.end()) return nullptr;
        boundFeedbackCache_ = &it->second;
        boundFeedbackCacheId_ = boundFeedback_;
        boundFeedbackCacheSerial_ = feedbackEraseSerial_;
    }
    return boundFeedbackCache_;
}

bool WebGLVkContext::transformFeedbackActive() const {
    const FeedbackObject* f = boundFeedbackObject();
    return f && f->active;
}

bool WebGLVkContext::transformFeedbackPaused() const {
    const FeedbackObject* f = boundFeedbackObject();
    return f && f->active && f->paused;
}

bool WebGLVkContext::feedbackCapturing() const {
    const FeedbackObject* f = boundFeedbackObject();
    return f && f->active && !f->paused;
}

void WebGLVkContext::beginTransformFeedback(GLenum primitiveMode) {
    if (primitiveMode != GL_POINTS && primitiveMode != GL_LINES && primitiveMode != GL_TRIANGLES) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    FeedbackObject& f = feedbacks_[boundFeedback_];
    auto progIt = programs_.find(currentProgramId_);
    if (f.active || progIt == programs_.end() || !progIt->second.linkStatus ||
        progIt->second.iface.feedbackVaryings.empty()) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    // Every buffer the program captures into needs a binding.
    for (uint32_t b = 0; b < progIt->second.iface.feedbackBuffers; ++b) {
        if (f.buffers[b].buffer == 0 || buffers_.count(f.buffers[b].buffer) == 0) {
            setSyntheticError(GL_INVALID_OPERATION);
            return;
        }
    }
    f.active = true;
    f.paused = false;
    f.primitiveMode = primitiveMode;
    f.program = currentProgramId_;
    f.records = 0;
}

// What the vertex stage stored is visible to every later use of the buffers.
void WebGLVkContext::feedbackWritesDone() {
    endRendering();
    render::cmdMemoryBarrier(commands(), VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
}

void WebGLVkContext::endTransformFeedback() {
    FeedbackObject& f = feedbacks_[boundFeedback_];
    if (!f.active) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    f.active = false;
    f.paused = false;
    feedbackWritesDone();
}

void WebGLVkContext::pauseTransformFeedback() {
    FeedbackObject& f = feedbacks_[boundFeedback_];
    if (!f.active || f.paused) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    f.paused = true;
    feedbackWritesDone();
}

void WebGLVkContext::resumeTransformFeedback() {
    FeedbackObject& f = feedbacks_[boundFeedback_];
    if (!f.active || !f.paused || f.program != currentProgramId_) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    f.paused = false;
}

// bindBufferBase / bindBufferRange on TRANSFORM_FEEDBACK_BUFFER: the bound
// object's binding `index`. Size 0 is the whole buffer.
bool WebGLVkContext::bindFeedbackBuffer(GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size) {
    if (index >= kMaxFeedbackBuffers || offset < 0 || size < 0 || offset % 4 != 0 || size % 4 != 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return false;
    }
    FeedbackObject& f = feedbacks_[boundFeedback_];
    if (f.active) {
        setSyntheticError(GL_INVALID_OPERATION);
        return false;
    }
    IndexedBuffer& slot = f.buffers[index];
    nameBuffer(slot.buffer, buffer);
    slot.offset = buffer != 0 ? offset : 0;
    slot.size = buffer != 0 ? size : 0;
    boundTransformFeedbackBuffer_ = buffer;
    return true;
}

void WebGLVkContext::transformFeedbackVaryings(GLuint program, const std::vector<std::string>& varyings,
                                               GLenum bufferMode) {
    auto it = programs_.find(program);
    if (it == programs_.end()) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    if (bufferMode != GL_INTERLEAVED_ATTRIBS && bufferMode != GL_SEPARATE_ATTRIBS) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    if (bufferMode == GL_SEPARATE_ATTRIBS && varyings.size() > kMaxFeedbackBuffers) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    // Takes effect at the next link.
    it->second.feedbackRequest = {varyings, bufferMode};
}

bool WebGLVkContext::getTransformFeedbackVarying(GLuint program, GLuint index, VkFeedbackVarying& out) {
    auto it = programs_.find(program);
    if (it == programs_.end()) {
        setSyntheticError(GL_INVALID_VALUE);
        return false;
    }
    const auto& varyings = it->second.iface.feedbackVaryings;
    if (index >= varyings.size()) {
        setSyntheticError(GL_INVALID_VALUE);
        return false;
    }
    out = varyings[index];
    return true;
}

// Whether a draw of `prog` reads a buffer of the bound transform feedback
// object, capturing or not, or captures to one that is bound anywhere else
// (WebGL 2 5.x forbids both).
bool WebGLVkContext::feedbackConflicts(const VkProgramResource& prog) const {
    const FeedbackObject* f = boundFeedbackObject();
    if (!f) return false;
    const bool capturing = feedbackCapturing();
    for (const IndexedBuffer& binding : f->buffers) {
        if (binding.buffer == 0) continue;
        if (capturing && doubleBound(binding.buffer)) return true;
        for (const VkVertexAttribute& attr : currentVao_->attributes)
            if (attr.enabled && attr.bufferId == binding.buffer) return true;
        for (GLuint point : prog.blockBindings)
            if (point < boundUniformBuffers_.size() && boundUniformBuffers_[point].buffer == binding.buffer)
                return true;
    }
    return false;
}

// The draw's capture, checked (ES 3.0 2.15.2): the primitive mode transform
// feedback began with, and room for every record in every bound buffer.
// Fills the shape's capture state.
bool WebGLVkContext::prepareFeedback(GLenum mode, uint32_t count, uint32_t instances, DrawShape& shape) {
    FeedbackObject& f = feedbacks_[boundFeedback_];
    const VkProgramResource& prog = programs_[f.program];
    if (mode != f.primitiveMode) {
        setSyntheticError(GL_INVALID_OPERATION);
        return false;
    }
    const uint32_t perInstance = count - count % primitiveVertices(mode);
    const uint64_t records = static_cast<uint64_t>(perInstance) * instances;
    for (uint32_t b = 0; b < prog.iface.feedbackBuffers; ++b) {
        const IndexedBuffer& binding = f.buffers[b];
        auto bIt = buffers_.find(binding.buffer);
        if (bIt == buffers_.end() || !bIt->second.isValid()) {
            setSyntheticError(GL_INVALID_OPERATION);
            return false;
        }
        const uint64_t size = static_cast<uint64_t>(bIt->second.size);
        const uint64_t offset = static_cast<uint64_t>(binding.offset);
        const uint64_t room = binding.size > 0 ? std::min<uint64_t>(static_cast<uint64_t>(binding.size),
                                                                    size > offset ? size - offset : 0)
                                               : (size > offset ? size - offset : 0);
        const uint64_t strideBytes = static_cast<uint64_t>(prog.iface.feedbackStrides[b]) * 4;
        const uint64_t totalRecs = static_cast<uint64_t>(f.records) + records;
        if (totalRecs < f.records || (strideBytes != 0 && totalRecs > room / strideBytes)) {
            LOG_ERROR("WebGLVkContext: transform feedback buffer %u has no room for the draw's records", b);
            setSyntheticError(GL_INVALID_OPERATION);
            return false;
        }
    }
    shape.feedback = true;
    shape.feedbackPush.base = f.records;
    shape.feedbackPush.first = shape.first;
    shape.feedbackPush.count = perInstance;
    return true;
}

// The capture a draw recorded: its records are written, and counted by an
// active TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN query.
void WebGLVkContext::feedbackDrawn(GLenum mode, const DrawShape& shape) {
    FeedbackObject& f = feedbacks_[boundFeedback_];
    const VkProgramResource& prog = programs_[f.program];
    const uint64_t records = static_cast<uint64_t>(shape.feedbackPush.count) * shape.instances;
    f.records += static_cast<uint32_t>(records);
    for (uint32_t b = 0; b < prog.iface.feedbackBuffers; ++b) {
        auto bIt = buffers_.find(f.buffers[b].buffer);
        if (bIt == buffers_.end()) continue;
        const auto begin = static_cast<VkDeviceSize>(f.buffers[b].offset);
        if (begin >= bIt->second.size) continue;
        const VkDeviceSize end =
            f.buffers[b].size > 0
                ? begin + std::min<VkDeviceSize>(static_cast<VkDeviceSize>(f.buffers[b].size), bIt->second.size - begin)
                : bIt->second.size;
        bufferWrittenByGpu(bIt->first, bIt->second, begin, end);
    }
    if (activeFeedbackQuery_ != 0) {
        QueryObject& q = queries_[activeFeedbackQuery_];
        q.count += records / primitiveVertices(mode);
        queryUsed(q, activeFeedbackQuery_);
    }
}

// The storage buffer descriptors of a capturing program's bindings: the
// bound ranges while capturing (the descriptor offset aligned down, the rest
// pushed as a word offset), else a placeholder nothing is written to.
void WebGLVkContext::feedbackDescriptors(const VkProgramResource& prog, DrawShape& shape,
                                         std::vector<VkDescriptorBufferInfo>& out) {
    out.clear();
    if (feedbackPlaceholder_.buffer == VK_NULL_HANDLE) {
        void* mapped = nullptr;
        context_.createBuffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                              feedbackPlaceholder_.buffer, feedbackPlaceholder_.memory, feedbackPlaceholder_.offset,
                              feedbackPlaceholder_.allocId, mapped);
    }
    const FeedbackObject& f = feedbacks_[boundFeedback_];
    const VkDeviceSize align = context_.deviceProperties().limits.minStorageBufferOffsetAlignment;
    for (uint32_t b = 0; b < prog.iface.feedbackBuffers; ++b) {
        auto bIt = shape.feedback ? buffers_.find(f.buffers[b].buffer) : buffers_.end();
        if (bIt == buffers_.end()) {
            out.push_back({feedbackPlaceholder_.buffer, 0, VK_WHOLE_SIZE});
            continue;
        }
        const VkDeviceSize offset = static_cast<VkDeviceSize>(f.buffers[b].offset);
        if (offset > bIt->second.size) {
            out.push_back({feedbackPlaceholder_.buffer, 0, VK_WHOLE_SIZE});
            continue;
        }
        const VkDeviceSize aligned = align > 0 ? offset / align * align : offset;
        shape.feedbackPush.wordOffset[b] = static_cast<uint32_t>((offset - aligned) / 4);
        out.push_back({bIt->second.buffer, aligned, VK_WHOLE_SIZE});
    }
}

void WebGLVkContext::destroyFeedback() {
    if (feedbackPlaceholder_.buffer != VK_NULL_HANDLE)
        context_.destroyBuffer(feedbackPlaceholder_.buffer, feedbackPlaceholder_.allocId);
    feedbackPlaceholder_ = VkBufferResource{};
}

} // namespace bro::webgl::vk
