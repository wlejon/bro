#include "webgl/vulkan/webgl_vk_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"
#include <algorithm>
#include <cstring>
#include <utility>

namespace bro::webgl::vk {

WebGLBuffer WebGLVkContext::createBuffer(GLuint id) {
    buffers_[id] = VkBufferResource{};
    return {id};
}

void WebGLVkContext::deleteBuffer(WebGLBuffer buf) {
    auto it = buf.id != 0 ? buffers_.find(buf.id) : buffers_.end();
    if (it == buffers_.end() || it->second.deleted) return;
    bindingsChanged();  // uniform buffer bindings drop it
    // The current vertex array and transform feedback object let go of it, as
    // every binding does. Others keep it, and it is here while one does.
    for (VkVertexAttribute& a : currentVao_->attributes)
        if (a.bufferId == buf.id) {
            nameBuffer(a.bufferId, 0);
            ++currentVao_->version;
        }
    if (currentVao_->elementArrayBufferId == buf.id) nameBuffer(currentVao_->elementArrayBufferId, 0);
    for (IndexedBuffer& b : feedbacks_[boundFeedback_].buffers)
        if (b.buffer == buf.id) {
            nameBuffer(b.buffer, 0);
            b = IndexedBuffer{};
        }
    if (boundArrayBuffer_ == buf.id) boundArrayBuffer_ = 0;
    if (boundElementArrayBuffer_ == buf.id) boundElementArrayBuffer_ = 0;
    if (boundPixelPackBuffer_ == buf.id) boundPixelPackBuffer_ = 0;
    if (boundPixelUnpackBuffer_ == buf.id) boundPixelUnpackBuffer_ = 0;
    if (boundUniformBuffer_ == buf.id) boundUniformBuffer_ = 0;
    for (IndexedBuffer& b : boundUniformBuffers_)
        if (b.buffer == buf.id) b = IndexedBuffer{};
    if (boundCopyReadBuffer_ == buf.id) boundCopyReadBuffer_ = 0;
    if (boundCopyWriteBuffer_ == buf.id) boundCopyWriteBuffer_ = 0;
    if (boundTransformFeedbackBuffer_ == buf.id) boundTransformFeedbackBuffer_ = 0;
    it->second.deleted = true;
    if (it->second.names == 0) dropBuffer(buf.id);
}

void WebGLVkContext::dropBuffer(GLuint id) {
    auto it = buffers_.find(id);
    releaseBuffer(it->second);
    buffers_.erase(it);
    ++bufferEraseSerial_;
}

// `slot`, of a vertex array or a transform feedback object, names `id` now;
// what it named goes if the page has deleted it and nothing else names it.
void WebGLVkContext::nameBuffer(GLuint& slot, GLuint id) {
    const GLuint old = std::exchange(slot, id);
    if (old == id) return;
    if (auto it = buffers_.find(id); id != 0 && it != buffers_.end()) ++it->second.names;
    auto it = old != 0 ? buffers_.find(old) : buffers_.end();
    if (it != buffers_.end() && --it->second.names == 0 && it->second.deleted) dropBuffer(old);
}

// WebGL 2 5.x: a buffer that is one of the bound transform feedback object's
// and bound anywhere else as well is in nobody's use.
bool WebGLVkContext::doubleBound(GLuint id) const {
    const FeedbackObject* f = boundFeedbackObject();
    const auto names = [id](const IndexedBuffer& b) { return b.buffer == id; };
    if (id == 0 || !f || std::none_of(f->buffers.begin(), f->buffers.end(), names)) return false;
    return id == boundArrayBuffer_ || id == boundElementArrayBuffer_ || id == boundPixelPackBuffer_ ||
           id == boundPixelUnpackBuffer_ || id == boundUniformBuffer_ || id == boundCopyReadBuffer_ ||
           id == boundCopyWriteBuffer_ ||
           std::any_of(boundUniformBuffers_.begin(), boundUniformBuffers_.end(), names) ||
           std::any_of(currentVao_->attributes.begin(), currentVao_->attributes.end(),
                       [id](const VkVertexAttribute& a) { return a.bufferId == id; });
}

// The buffer at `target`, for a call that reads or writes it; 0 (with the
// error) when there is none, or it is double bound.
GLuint WebGLVkContext::usableBuffer(GLenum target) {
    const GLuint id = getBoundBufferId(target);
    if (id != 0 && !doubleBound(id)) return id;
    setSyntheticError(GL_INVALID_OPERATION);
    return 0;
}

namespace {

bool bufferTargetValid(GLenum target) {
    switch (target) {
        case GL_ARRAY_BUFFER: case GL_ELEMENT_ARRAY_BUFFER: case GL_PIXEL_PACK_BUFFER:
        case GL_PIXEL_UNPACK_BUFFER: case GL_UNIFORM_BUFFER: case GL_COPY_READ_BUFFER:
        case GL_COPY_WRITE_BUFFER: case GL_TRANSFORM_FEEDBACK_BUFFER:
            return true;
        default: return false;
    }
}

// The nine STREAM / STATIC / DYNAMIC x DRAW / READ / COPY hints; the DRAW ones
// only for WebGL 1.
bool bufferUsageValid(GLenum usage, bool webgl1) {
    return usage >= GL_STREAM_DRAW && usage <= GL_DYNAMIC_COPY && (webgl1 ? (usage & 3) == 0 : (usage & 3) != 3);
}

} // namespace

GLuint WebGLVkContext::getBoundBufferId(GLenum target) const {
    switch (target) {
        case GL_ARRAY_BUFFER: return boundArrayBuffer_;
        case GL_ELEMENT_ARRAY_BUFFER: return boundElementArrayBuffer_;
        case GL_PIXEL_PACK_BUFFER: return boundPixelPackBuffer_;
        case GL_PIXEL_UNPACK_BUFFER: return boundPixelUnpackBuffer_;
        case GL_UNIFORM_BUFFER: return boundUniformBuffer_;
        case GL_COPY_READ_BUFFER: return boundCopyReadBuffer_;
        case GL_COPY_WRITE_BUFFER: return boundCopyWriteBuffer_;
        case GL_TRANSFORM_FEEDBACK_BUFFER: return boundTransformFeedbackBuffer_;
        default: return 0;
    }
}

bool WebGLVkContext::getBufferParameter(GLenum target, GLenum pname, GLint& out) {
    if (!bufferTargetValid(target) || (pname != GL_BUFFER_SIZE && pname != GL_BUFFER_USAGE)) {
        setSyntheticError(GL_INVALID_ENUM);
        return false;
    }
    auto it = buffers_.find(getBoundBufferId(target));
    if (it == buffers_.end()) {
        setSyntheticError(GL_INVALID_OPERATION);
        return false;
    }
    out = pname == GL_BUFFER_SIZE ? static_cast<GLint>(it->second.size) : static_cast<GLint>(it->second.usage);
    return true;
}

GLuint WebGLVkContext::boundBuffer(GLenum target) {
    return getBoundBufferId(target);
}

int64_t WebGLVkContext::boundBufferSize(GLenum target) {
    GLuint id = getBoundBufferId(target);
    if (id == 0) return 0;
    auto it = buffers_.find(id);
    return (it != buffers_.end()) ? static_cast<int64_t>(it->second.size) : 0;
}

GLboolean WebGLVkContext::isBuffer(WebGLBuffer buf) const {
    auto it = buf.id != 0 ? buffers_.find(buf.id) : buffers_.end();
    return it != buffers_.end() && it->second.everBound && !it->second.deleted ? GL_TRUE : GL_FALSE;
}

// A bind of `id`: 0, or a live buffer, which isBuffer answers for from now
// on. INVALID_OPERATION for a deleted one (or one from before a context loss),
// and for one of indices bound as anything else or the other way round.
bool WebGLVkContext::markBufferBound(GLenum target, GLuint id) {
    if (id == 0) return true;
    auto it = buffers_.find(id);
    if (it == buffers_.end() || it->second.deleted) {
        setSyntheticError(GL_INVALID_OPERATION);
        return false;
    }
    if (target != GL_COPY_READ_BUFFER && target != GL_COPY_WRITE_BUFFER) {
        using Holds = VkBufferResource::Holds;
        const Holds holds = target == GL_ELEMENT_ARRAY_BUFFER ? Holds::Indices : Holds::Other;
        if (it->second.holds != Holds::Undecided && it->second.holds != holds) {
            setSyntheticError(GL_INVALID_OPERATION);
            return false;
        }
        it->second.holds = holds;
    }
    it->second.everBound = true;
    return true;
}

bool WebGLVkContext::bindBuffer(GLenum target, WebGLBuffer buf) {
    if (!bufferTargetValid(target)) {
        setSyntheticError(GL_INVALID_ENUM);
        return false;
    }
    if (!markBufferBound(target, buf.id)) return false;
    switch (target) {
        case GL_ARRAY_BUFFER:
            boundArrayBuffer_ = buf.id;
            break;
        case GL_ELEMENT_ARRAY_BUFFER:
            boundElementArrayBuffer_ = buf.id;
            nameBuffer(currentVao_->elementArrayBufferId, buf.id);
            break;
        case GL_PIXEL_PACK_BUFFER:
            boundPixelPackBuffer_ = buf.id;
            break;
        case GL_PIXEL_UNPACK_BUFFER:
            boundPixelUnpackBuffer_ = buf.id;
            break;
        case GL_UNIFORM_BUFFER:
            boundUniformBuffer_ = buf.id;
            break;
        case GL_COPY_READ_BUFFER:
            boundCopyReadBuffer_ = buf.id;
            break;
        case GL_COPY_WRITE_BUFFER:
            boundCopyWriteBuffer_ = buf.id;
            break;
        case GL_TRANSFORM_FEEDBACK_BUFFER:
            boundTransformFeedbackBuffer_ = buf.id;
            break;
        default: break;
    }
    return true;
}

void WebGLVkContext::bindBufferBase(GLenum target, GLuint index, WebGLBuffer buf) {
    if (target != GL_TRANSFORM_FEEDBACK_BUFFER && target != GL_UNIFORM_BUFFER) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    if (!markBufferBound(target, buf.id)) return;
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER) {
        bindFeedbackBuffer(index, buf.id, 0, 0);
        return;
    }
    if (index >= boundUniformBuffers_.size()) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    boundUniformBuffers_[index] = {buf.id, 0, 0};
    boundUniformBuffer_ = buf.id;
    bindingsChanged();
}

// The range is checked against the buffer when a draw uses it (it may be
// bound before the buffer has storage, or the storage may change).
void WebGLVkContext::bindBufferRange(GLenum target, GLuint index, WebGLBuffer buf, GLintptr offset,
                                     GLsizeiptr size) {
    if (target != GL_TRANSFORM_FEEDBACK_BUFFER && target != GL_UNIFORM_BUFFER) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    if (!markBufferBound(target, buf.id)) return;
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER) {
        if (buf.id != 0 && size <= 0) {
            setSyntheticError(GL_INVALID_VALUE);
            return;
        }
        bindFeedbackBuffer(index, buf.id, offset, size);
        return;
    }
    if (index >= boundUniformBuffers_.size() || offset < 0 || (buf.id != 0 && size <= 0)) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    const auto alignment =
        static_cast<GLintptr>(context_.deviceProperties().limits.minUniformBufferOffsetAlignment);
    if (alignment > 0 && offset % alignment != 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    boundUniformBuffers_[index] = {buf.id, buf.id != 0 ? offset : 0, buf.id != 0 ? size : 0};
    boundUniformBuffer_ = buf.id;
    bindingsChanged();
}

GLuint WebGLVkContext::indexedBuffer(GLenum target, GLuint index) {
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER) {
        if (index < kMaxFeedbackBuffers) return feedbacks_[boundFeedback_].buffers[index].buffer;
    } else if (index < boundUniformBuffers_.size()) {
        return boundUniformBuffers_[index].buffer;
    }
    setSyntheticError(GL_INVALID_VALUE);
    return 0;
}

int64_t WebGLVkContext::getIndexedBufferParameter(GLenum pname, GLuint index) {
    if (pname == GL_TRANSFORM_FEEDBACK_BUFFER_START || pname == GL_TRANSFORM_FEEDBACK_BUFFER_SIZE) {
        if (index >= kMaxFeedbackBuffers) {
            setSyntheticError(GL_INVALID_VALUE);
            return 0;
        }
        const IndexedBuffer& b = feedbacks_[boundFeedback_].buffers[index];
        return pname == GL_TRANSFORM_FEEDBACK_BUFFER_START ? b.offset : b.size;
    }
    if (index >= boundUniformBuffers_.size()) {
        setSyntheticError(GL_INVALID_VALUE);
        return 0;
    }
    const IndexedBuffer& b = boundUniformBuffers_[index];
    if (pname == GL_UNIFORM_BUFFER_START) return b.offset;
    if (pname == GL_UNIFORM_BUFFER_SIZE) return b.size;
    setSyntheticError(GL_INVALID_ENUM);
    return 0;
}

void WebGLVkContext::bufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    bufferDataImpl(target, size, data, nullptr, usage);
}

void WebGLVkContext::bufferDataTake(GLenum target, std::vector<uint8_t>& data, GLenum usage) {
    bufferDataImpl(target, static_cast<GLsizeiptr>(data.size()), data.data(), &data, usage);
}

void WebGLVkContext::bufferDataImpl(GLenum target, GLsizeiptr size, const void* data, std::vector<uint8_t>* take,
                                    GLenum usage) {
    if (!bufferTargetValid(target) || !bufferUsageValid(usage, webgl1())) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    if (size < 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    const GLuint bufId = usableBuffer(target);
    if (bufId == 0) return;

    VkBufferResource& res = buffers_[bufId];
    bindingsChanged();  // a uniform block's range is checked against the size, and storage may be new
    // Re-specifying a mapped buffer unmaps it (ES 3.0 2.10.3); its contents
    // are replaced, so nothing is written back.
    res.isMapped = false;
    res.mappedPtr = nullptr;
    const VkDeviceSize newSize = static_cast<VkDeviceSize>(size);
    // Re-specifying at the same size keeps the VkBuffer: the new contents are
    // a copy ordered after the draws that read the old ones. A new size gets a
    // new buffer; the old one lives until the GPU is done with it.
    if (res.isValid() && res.size != newSize) releaseBuffer(res);

    res.size = newSize;
    res.usage = usage;
    if (take) {
        // The caller's bytes become the contents; it gets the old ones.
        res.shadowData.swap(*take);
    } else {
        // Built aside and swapped in: `data` may alias the old contents.
        if (static_cast<uint64_t>(size) > std::numeric_limits<size_t>::max()) {
            setSyntheticError(GL_OUT_OF_MEMORY);
            return;
        }
        std::vector<uint8_t> contents(static_cast<size_t>(size), 0);
        if (data && size > 0) std::memcpy(contents.data(), data, static_cast<size_t>(size));
        res.shadowData.swap(contents);
    }
    ++res.version;
    // The new contents are the CPU's: nothing the GPU wrote before is newer.
    res.deviceNewer = false;
    res.dirtyBegin = res.dirtyEnd = 0;
    res.download.writes = ~0ull;
    if (size == 0) return;

    if (!res.isValid()) {
        const VkBufferUsageFlags usage =
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        void* mapped = nullptr;
        if (!context_.createBuffer(res.size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                   res.buffer, res.memory, res.offset, res.allocId, mapped)) {
            LOG_ERROR("WebGLVkContext: Failed to allocate VkBuffer (%zu bytes)", static_cast<size_t>(size));
            res.size = 0;
            res.shadowData.clear();
            setSyntheticError(GL_OUT_OF_MEMORY);
            return;
        }
    }
    uploadToBuffer(res, 0, res.shadowData.data(), res.size);
}

void WebGLVkContext::bufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    bufferSubDataImpl(target, offset, size, data, nullptr);
}

void WebGLVkContext::bufferSubDataTake(GLenum target, GLintptr offset, std::vector<uint8_t>& data) {
    bufferSubDataImpl(target, offset, static_cast<GLsizeiptr>(data.size()), data.data(), &data);
}

void WebGLVkContext::bufferSubDataImpl(GLenum target, GLintptr offset, GLsizeiptr size, const void* data,
                                       std::vector<uint8_t>* take) {
    const GLuint bufId = usableBuffer(target);
    if (bufId == 0) return;
    if (offset < 0 || size < 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    VkBufferResource& res = buffers_[bufId];
    if (static_cast<uint64_t>(offset) > res.size ||
        static_cast<uint64_t>(size) > res.size - static_cast<uint64_t>(offset)) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    if (!data || size == 0 || !res.isValid()) return;
    syncShadow(res);

    // Replacing every byte of an unmapped buffer, the caller's own bytes
    // become the CPU copy (a swap; it gets the old one back).
    if (take && offset == 0 && take->size() == res.shadowData.size() && !res.isMapped)
        res.shadowData.swap(*take);
    else
        std::memcpy(res.shadowData.data() + offset, data, static_cast<size_t>(size));
    uploadToBuffer(res, static_cast<VkDeviceSize>(offset), res.shadowData.data() + offset,
                   static_cast<VkDeviceSize>(size));
}

void WebGLVkContext::getBufferSubData(GLenum target, GLintptr srcByteOffset, void* dstData, GLsizeiptr length) {
    const GLuint bufId = usableBuffer(target);
    if (bufId == 0) return;
    if (srcByteOffset < 0 || length < 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    VkBufferResource& res = buffers_[bufId];
    if (static_cast<uint64_t>(srcByteOffset) > res.shadowData.size() ||
        static_cast<uint64_t>(length) > res.shadowData.size() - static_cast<uint64_t>(srcByteOffset)) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    if (dstData && length > 0) {
        // A buffer read back once is likely read back again: later fences
        // copy its GPU writes out ahead (recordBufferDownloads).
        if (res.deviceNewer) res.cpuReader = true;
        const auto begin = static_cast<VkDeviceSize>(srcByteOffset);
        syncShadow(res, begin, begin + static_cast<VkDeviceSize>(length));
        std::memcpy(dstData, res.shadowData.data() + srcByteOffset, length);
    }
}

void WebGLVkContext::bufferWrittenByGpu(GLuint id, VkBufferResource& res, VkDeviceSize begin, VkDeviceSize end) {
    end = std::min(end, res.size);
    ++res.version;
    if (begin >= end) return;
    if (res.deviceNewer) {
        res.dirtyBegin = std::min(res.dirtyBegin, begin);
        res.dirtyEnd = std::max(res.dirtyEnd, end);
    } else {
        res.dirtyBegin = begin;
        res.dirtyEnd = end;
        res.deviceNewer = true;
    }
    ++res.deviceWrites;
    if (res.writeTicket != kUnsubmittedTicket) {
        res.writeTicket = kUnsubmittedTicket;
        unsubmittedBufferWrites_.push_back(id);
    }
    // STREAM_READ / STATIC_READ / DYNAMIC_READ, or read back before.
    const bool readHint = (res.usage & 3) == 1;
    if ((readHint || res.cpuReader) && !res.downloadListed) {
        res.downloadListed = true;
        downloadCandidates_.push_back(id);
    }
}

void WebGLVkContext::bufferWritesSubmitted() {
    for (GLuint id : unsubmittedBufferWrites_) {
        auto it = buffers_.find(id);
        if (it == buffers_.end()) continue;
        if (it->second.writeTicket == kUnsubmittedTicket) it->second.writeTicket = stream_.lastTicket();
        if (it->second.download.ticket == kUnsubmittedTicket) it->second.download.ticket = stream_.lastTicket();
    }
    unsubmittedBufferWrites_.clear();
}

// Recorded just before fenceSync submits: the fence then covers the copies,
// so once the app sees it signalled, getBufferSubData has nothing to wait for.
void WebGLVkContext::recordBufferDownloads() {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    for (GLuint id : downloadCandidates_) {
        auto it = buffers_.find(id);
        if (it == buffers_.end()) continue;
        VkBufferResource& res = it->second;
        res.downloadListed = false;
        if (!res.deviceNewer || !res.isValid() || res.download.writes == res.deviceWrites) continue;
        BufferDownload& d = res.download;
        if (d.capacity < res.size) {
            if (d.buffer != VK_NULL_HANDLE) {
                render::VulkanContext* ctx = &context_;
                VkBuffer dead = d.buffer;
                uint64_t allocId = d.allocId;
                stream_.defer([ctx, dead, allocId] { ctx->destroyBuffer(dead, allocId); });
            }
            d = BufferDownload{};
            if (!createHostReadable(res.size, d.buffer, d.memory, d.memoryOffset, d.allocId, d.mapped)) {
                d = BufferDownload{};
                continue;
            }
            d.capacity = res.size;
        }
        if (cmd == VK_NULL_HANDLE) cmd = transferCommands();
        const VkDeviceSize size = res.dirtyEnd - res.dirtyBegin;
        render::cmdBufferBarrier(cmd, res.buffer, res.dirtyBegin, size,
                                 VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy region{res.dirtyBegin, res.dirtyBegin, size};
        vkCmdCopyBuffer(cmd, res.buffer, d.buffer, 1, &region);
        d.begin = res.dirtyBegin;
        d.end = res.dirtyEnd;
        d.writes = res.deviceWrites;
        d.ticket = kUnsubmittedTicket;
        unsubmittedBufferWrites_.push_back(id);
    }
    downloadCandidates_.clear();
    if (cmd != VK_NULL_HANDLE)
        render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
}

bool WebGLVkContext::syncShadow(VkBufferResource& res, VkDeviceSize begin, VkDeviceSize end) {
    if (!res.deviceNewer) return true;
    if (!res.isValid() || res.size == 0) {
        res.deviceNewer = false;
        return true;
    }
    // Only bytes the GPU wrote need reading; the rest of the request is current.
    begin = std::max(begin, res.dirtyBegin);
    end = std::min(end, res.dirtyEnd);
    const bool whole = begin <= res.dirtyBegin && end >= res.dirtyEnd;
    if (begin < end) {
        const VkDeviceSize size = end - begin;
        auto& queue = context_.queue();
        const BufferDownload& d = res.download;
        if (d.buffer != VK_NULL_HANDLE && d.writes == res.deviceWrites && d.begin <= begin && d.end >= end) {
            // Copied out at a fenceSync: wait for that copy alone, which the
            // usual caller has already seen complete through its fence.
            if (d.ticket == kUnsubmittedTicket) flushCommands();
            if (!queue.isComplete(res.download.ticket) && !queue.wait(res.download.ticket)) return false;
            std::memcpy(res.shadowData.data() + begin, static_cast<const uint8_t*>(d.mapped) + begin,
                        static_cast<size_t>(size));
        } else {
            void* mapped = readbackMemory(size);
            if (!mapped) return false;
            auto record = [&](VkCommandBuffer cmd) {
                const VkBufferCopy region{begin, 0, size};
                vkCmdCopyBuffer(cmd, res.buffer, readback_.buffer, 1, &region);
                render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                         VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            };
            if (res.writeTicket != kUnsubmittedTicket && queue.isComplete(res.writeTicket)) {
                // The last write is done: copy on a submission of its own and
                // wait for just that, not for the work recorded since.
                if (!queue.submitImmediate(record)) return false;
            } else {
                record(transferCommands());
                if (!waitForCommands()) return false;
            }
            std::memcpy(res.shadowData.data() + begin, mapped, static_cast<size_t>(size));
        }
    }
    if (whole) {
        res.deviceNewer = false;
        res.dirtyBegin = res.dirtyEnd = 0;
    }
    return true;
}

void WebGLVkContext::copyBufferSubData(GLenum readTarget, GLenum writeTarget,
                                       GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size)
{
    const GLuint readId = usableBuffer(readTarget);
    const GLuint writeId = readId != 0 ? usableBuffer(writeTarget) : 0;
    if (writeId == 0) return;
    if (readOffset < 0 || writeOffset < 0 || size < 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    VkBufferResource& readRes = buffers_[readId];
    VkBufferResource& writeRes = buffers_[writeId];
    // Indices are copied to indices only (WebGL 2 3.7.3); a buffer still of
    // neither kind takes the other's.
    using Holds = VkBufferResource::Holds;
    if (readRes.holds != Holds::Undecided && writeRes.holds != Holds::Undecided && readRes.holds != writeRes.holds) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    if (writeRes.holds == Holds::Undecided) writeRes.holds = readRes.holds;

    if (static_cast<uint64_t>(readOffset) > readRes.shadowData.size() ||
        static_cast<uint64_t>(size) > readRes.shadowData.size() - static_cast<uint64_t>(readOffset) ||
        static_cast<uint64_t>(writeOffset) > writeRes.shadowData.size() ||
        static_cast<uint64_t>(size) > writeRes.shadowData.size() - static_cast<uint64_t>(writeOffset)) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    if (size == 0) return;

    syncShadow(readRes);
    syncShadow(writeRes);
    std::memmove(writeRes.shadowData.data() + writeOffset,
                 readRes.shadowData.data() + readOffset, size);
    uploadToBuffer(writeRes, static_cast<VkDeviceSize>(writeOffset),
                   writeRes.shadowData.data() + writeOffset, static_cast<VkDeviceSize>(size));
}

void* WebGLVkContext::mapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    const GLuint bufId = usableBuffer(target);
    if (bufId == 0) return nullptr;
    constexpr GLbitfield allMask = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT |
                                   GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT |
                                   GL_MAP_FLUSH_EXPLICIT_BIT | GL_MAP_UNSYNCHRONIZED_BIT;
    if ((access & ~allMask) != 0 || (access & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT)) == 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return nullptr;
    }
    constexpr GLbitfield notWithRead = GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT |
                                       GL_MAP_UNSYNCHRONIZED_BIT;
    if (((access & (GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT)) != 0 &&
         !(access & GL_MAP_WRITE_BIT)) ||
        ((access & GL_MAP_READ_BIT) && (access & notWithRead) != 0)) {
        setSyntheticError(GL_INVALID_OPERATION);
        return nullptr;
    }
    if (offset < 0 || length <= 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return nullptr;
    }
    VkBufferResource& res = buffers_[bufId];
    if (res.isMapped) {
        setSyntheticError(GL_INVALID_OPERATION);
        return nullptr;
    }
    if (!res.isValid() || static_cast<uint64_t>(offset) > res.size ||
        static_cast<uint64_t>(length) > res.size - static_cast<uint64_t>(offset)) {
        setSyntheticError(GL_INVALID_VALUE);
        return nullptr;
    }

    // The mapping is bro's CPU copy of the buffer; unmapping (or an explicit
    // flush) uploads what was written. UNSYNCHRONIZED needs nothing more: the
    // upload is ordered after the draws already recorded, never racing them.
    syncShadow(res);
    res.isMapped = true;
    res.mappedPtr = res.shadowData.data() + offset;
    res.mappedOffset = static_cast<VkDeviceSize>(offset);
    res.mappedLength = static_cast<VkDeviceSize>(length);
    res.mappedAccess = access;
    return res.mappedPtr;
}

bool WebGLVkContext::unmapBuffer(GLenum target) {
    GLuint bufId = getBoundBufferId(target);
    if (bufId == 0) {
        setSyntheticError(GL_INVALID_OPERATION);
        return false;
    }
    VkBufferResource& res = buffers_[bufId];
    if (!res.isMapped) {
        setSyntheticError(GL_INVALID_OPERATION);
        return false;
    }

    // Only the mapped range, and only when the mapping wrote without explicit
    // flushes (those uploaded as they came).
    if ((res.mappedAccess & GL_MAP_WRITE_BIT) && !(res.mappedAccess & GL_MAP_FLUSH_EXPLICIT_BIT))
        uploadToBuffer(res, res.mappedOffset, res.shadowData.data() + res.mappedOffset, res.mappedLength);

    res.isMapped = false;
    res.mappedPtr = nullptr;
    return true;
}

void WebGLVkContext::flushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length) {
    GLuint bufId = getBoundBufferId(target);
    if (bufId == 0 || !buffers_[bufId].isMapped ||
        !(buffers_[bufId].mappedAccess & GL_MAP_FLUSH_EXPLICIT_BIT)) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    VkBufferResource& res = buffers_[bufId];
    // `offset` is relative to the mapped range (ES 3.0 2.10.3).
    if (offset < 0 || length < 0 || static_cast<uint64_t>(offset) > res.mappedLength ||
        static_cast<uint64_t>(length) > res.mappedLength - static_cast<uint64_t>(offset)) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    if (length > 0) {
        const VkDeviceSize at = res.mappedOffset + static_cast<VkDeviceSize>(offset);
        uploadToBuffer(res, at, res.shadowData.data() + at, static_cast<VkDeviceSize>(length));
    }
}

} // namespace bro::webgl::vk
