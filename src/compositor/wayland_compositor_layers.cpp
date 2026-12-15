// Client layer, drag-icon, and cursor acquisition for WaylandCompositor,
// including CPU compositing of wl_shm (ShmFd) client surfaces (GTK portals,
// software clients).

#include "compositor/wayland_compositor.h"
#include "render/layer_source.h"
#include "render/ui_layer.h"

#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#if BRO_HAVE_WAYLAND_SERVER
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bro::compositor {

#if BRO_HAVE_WAYLAND_SERVER
namespace {

constexpr uint32_t kArgb8888 = 0x34325241, kXrgb8888 = 0x34325258;  // 'AR24', 'XR24'

bool isShmBgra(const brocompositor::SharedImage& img) {
    return img.type == brocompositor::ImageHandleType::ShmFd && !img.planes.empty() &&
           (img.drm_format == kArgb8888 || img.drm_format == kXrgb8888);
}

bool preadAll(int fd, uint8_t* dst, size_t n, off_t offset) {
    size_t done = 0;
    while (done < n) {
        const ssize_t r = ::pread(fd, dst + done, n - done, offset + static_cast<off_t>(done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;  // truncated by client
        done += static_cast<size_t>(r);
    }
    return true;
}

// Reads a wl_shm BGRA/XRGB buffer into tightly packed premultiplied BGRA (XRGB made opaque).
// Uses mmap only when F_SEAL_SHRINK guarantees the client cannot truncate the fd under us
// (causing SIGBUS); otherwise reads safely via pread().
bool readShmImage(const brocompositor::SharedImage& img, std::vector<uint8_t>& out) {
    if (img.width == 0 || img.height == 0 || img.width > 16384 || img.height > 16384 || img.planes.empty()) {
        return false;
    }
    const auto& plane = img.planes[0];
    const size_t rowBytes = static_cast<size_t>(img.width) * 4;
    if (plane.stride < rowBytes) return false;
    if (static_cast<size_t>(plane.stride) > (SIZE_MAX - static_cast<size_t>(plane.offset)) / img.height) {
        return false;
    }
    const size_t len = static_cast<size_t>(plane.offset) + static_cast<size_t>(plane.stride) * img.height;
    const int fd = brocompositor::wl::fd_of(plane.handle);
    if (fd < 0) return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<size_t>(st.st_size) < len) return false;
    out.resize(rowBytes * img.height);
    const int seals = ::fcntl(fd, F_GET_SEALS);
    if (seals >= 0 && (seals & F_SEAL_SHRINK) != 0) {
        void* map = ::mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) return false;
        const auto* src = static_cast<const uint8_t*>(map) + plane.offset;
        for (uint32_t row = 0; row < img.height; ++row)
            std::memcpy(out.data() + row * rowBytes, src + static_cast<size_t>(row) * plane.stride, rowBytes);
        ::munmap(map, len);
    } else if (plane.stride == rowBytes) {
        if (!preadAll(fd, out.data(), rowBytes * img.height, static_cast<off_t>(plane.offset))) return false;
    } else {
        for (uint32_t row = 0; row < img.height; ++row) {
            const off_t rowOff = static_cast<off_t>(plane.offset) + static_cast<off_t>(row) * plane.stride;
            if (!preadAll(fd, out.data() + row * rowBytes, rowBytes, rowOff)) return false;
        }
    }
    if (img.drm_format == kXrgb8888)
        for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
    return true;
}

render::UILayer buildClientQuad(const brocompositor::wl::SurfaceNode& node, float baseX, float baseY,
                                uint32_t imgW, uint32_t imgH, float scaleX, float scaleY) {
    render::UILayer layer;
    layer.quad.x = baseX + static_cast<float>(node.offset.x) * scaleX;
    layer.quad.y = baseY + static_cast<float>(node.offset.y) * scaleY;
    const bool logical = node.size.width > 0 && node.size.height > 0;
    layer.quad.w = static_cast<float>(logical ? node.size.width : static_cast<int32_t>(imgW)) * scaleX;
    layer.quad.h = static_cast<float>(logical ? node.size.height : static_cast<int32_t>(imgH)) * scaleY;
    layer.quad.clipW = -1.0f;
    return layer;
}

render::DmabufLayerSource buildDmabufSource(const brocompositor::SharedImage& img,
                                            const brocompositor::Frame& frame) {
    render::DmabufLayerSource dmabufSrc;
    dmabufSrc.bufferId = img.id;
    dmabufSrc.width = img.width;
    dmabufSrc.height = img.height;
    dmabufSrc.drmFormat = img.drm_format;
    dmabufSrc.modifier = img.drm_modifier;
    const size_t planeCount = std::min<size_t>(img.planes.size(), 4);
    dmabufSrc.planeCount = static_cast<uint32_t>(planeCount);
    for (size_t p = 0; p < planeCount; ++p) {
        dmabufSrc.fds[p] = brocompositor::wl::fd_of(img.planes[p].handle);
        dmabufSrc.strides[p] = img.planes[p].stride;
        dmabufSrc.offsets[p] = img.planes[p].offset;
    }
    dmabufSrc.syncFd = brocompositor::wl::fd_of(frame.sync_fd);
    return dmabufSrc;
}

uint32_t monitorForQuad(const brocompositor::wl::ServerBackend& backend, const render::LayerQuad& quad) {
    const auto mons = backend.monitors();
    if (mons.size() <= 1) return mons.empty() ? 0u : static_cast<uint32_t>(mons.front().id);
    const float cx = quad.x + quad.w * 0.5f;
    const float cy = quad.y + quad.h * 0.5f;
    for (const auto& mon : mons) {
        if (cx >= static_cast<float>(mon.bounds.x) && cx < static_cast<float>(mon.bounds.x + mon.bounds.width) &&
            cy >= static_cast<float>(mon.bounds.y) && cy < static_cast<float>(mon.bounds.y + mon.bounds.height)) {
            return static_cast<uint32_t>(mon.id);
        }
    }
    return static_cast<uint32_t>(mons.front().id);
}

}  // namespace

void WaylandCompositor::appendSurfaceNode(const brocompositor::wl::SurfaceNode& node, float baseX, float baseY,
                                          std::vector<render::UILayer>& outLayers,
                                          std::vector<LeasedSurfaceFrame>& leasedFrames,
                                          float scaleX, float scaleY, uint32_t monitorId) {
    if (!backend_) return;
    auto surface = backend_->surface(node.surface);
    if (!surface) return;
    auto frameOpt = surface->acquire();
    if (!frameOpt) return;
    auto imgOpt = surface->image(frameOpt->image_id);
    if (!imgOpt) {
        surface->release(*frameOpt);
        return;
    }

    render::LayerQuad placedQuad{};
    if (imgOpt->type == brocompositor::ImageHandleType::DmaBuf) {
        render::UILayer layer = buildClientQuad(node, baseX, baseY, imgOpt->width, imgOpt->height, scaleX, scaleY);
        placedQuad = layer.quad;
        layer.content = buildDmabufSource(*imgOpt, *frameOpt);
        outLayers.push_back(std::move(layer));
    } else if (isShmBgra(*imgOpt)) {
        auto& entry = shmSurfaces_[static_cast<uint32_t>(node.surface)];
        if (entry.imageId != frameOpt->image_id || entry.sequence != frameOpt->sequence || !entry.image) {
            std::vector<uint8_t> pixels;
            if (!readShmImage(*imgOpt, pixels)) {
                surface->release(*frameOpt);
                return;
            }
            const SkImageInfo info = SkImageInfo::Make(static_cast<int>(imgOpt->width),
                                                       static_cast<int>(imgOpt->height),
                                                       kBGRA_8888_SkColorType, kPremul_SkAlphaType);
            sk_sp<SkImage> skImg = SkImages::RasterFromPixmapCopy(
                SkPixmap(info, pixels.data(), static_cast<size_t>(imgOpt->width) * 4));
            if (!skImg) {
                surface->release(*frameOpt);
                return;
            }
            entry.imageId = frameOpt->image_id;
            entry.sequence = frameOpt->sequence;
            entry.image = std::move(skImg);
        }

        render::UILayer layer = buildClientQuad(node, baseX, baseY, imgOpt->width, imgOpt->height, scaleX, scaleY);
        placedQuad = layer.quad;
        const uint64_t key = (static_cast<uint64_t>(node.surface) << 40) ^ frameOpt->sequence ^
                             (frameOpt->image_id << 16) ^ 0x53484d31ull;
        layer.content = render::ShmClientLayer{entry.image, key};
        outLayers.push_back(std::move(layer));
    } else {
        surface->release(*frameOpt);
        return;
    }

    LeasedSurfaceFrame leased;
    leased.surfaceId = static_cast<uint32_t>(node.surface);
    leased.monitorId = monitorId != 0 ? monitorId : monitorForQuad(*backend_, placedQuad);
    leased.surface = surface;
    leased.frame = *frameOpt;
    leasedFrames.push_back(std::move(leased));
}

void WaylandCompositor::appendLayerShell(brocompositor::wl::Layer which, std::vector<render::UILayer>& out,
                                         std::vector<LeasedSurfaceFrame>& leased) {
    if (!backend_) return;
    for (const auto& ls : backend_->layer_surfaces()) {
        if (!ls.mapped || ls.layer != which) continue;
        for (const auto& node : backend_->layer_surface_tree(ls.id))
            appendSurfaceNode(node, static_cast<float>(ls.rect.x), static_cast<float>(ls.rect.y), out, leased);
    }
}
#endif

std::vector<LeasedSurfaceFrame> WaylandCompositor::acquireClientLayers(std::vector<render::UILayer>& outLayers) {
#if BRO_HAVE_WAYLAND_SERVER
    std::vector<render::ClientWindowRef> refs;
    for (const auto& w : stack()) refs.push_back(render::ClientWindowRef{w.id, false, 0.0f, 0.0f});
    return acquireClientLayers(refs, render::kClientLayersBelow | render::kClientLayersAbove, outLayers);
#else
    (void)outLayers;
    return {};
#endif
}

std::vector<LeasedSurfaceFrame> WaylandCompositor::acquireClientLayers(std::span<const render::ClientWindowRef> windows,
                                                                       uint32_t parts,
                                                                       std::vector<render::UILayer>& outLayers) {
#if BRO_HAVE_WAYLAND_SERVER
    if (!backend_) return {};
    auto& b = *backend_;
    std::vector<LeasedSurfaceFrame> leased;
    using Layer = brocompositor::wl::Layer;

    // Locked: the lock surfaces alone, above everything.
    if (b.session_lock_state() != brocompositor::wl::LockState::Unlocked) {
        if (!(parts & render::kClientLayersAbove)) return leased;
        for (const auto& mon : b.monitors())
            for (const auto& node : b.lock_surface_tree(mon.id))
                appendSurfaceNode(node, static_cast<float>(mon.bounds.x), static_cast<float>(mon.bounds.y),
                                  outLayers, leased, 1.0f, 1.0f, static_cast<uint32_t>(mon.id));
        return leased;
    }

    if (parts & render::kClientLayersBelow) {
        appendLayerShell(Layer::Background, outLayers, leased);
        appendLayerShell(Layer::Bottom, outLayers, leased);
    }
    for (const auto& ref : windows) {
        if (!b.visible(ref.windowId)) continue;
        float wx = ref.x, wy = ref.y;
        float sx = 1.0f, sy = 1.0f;
        if (!ref.pinned) {
            auto snap = b.query(ref.windowId);
            if (!snap) continue;
            wx = static_cast<float>(snap->frame.x);
            wy = static_cast<float>(snap->frame.y);
        } else if (ref.w > 0.0f && ref.h > 0.0f) {
            if (auto snap = b.query(ref.windowId); snap && snap->frame.width > 0 && snap->frame.height > 0) {
                const float fw = static_cast<float>(snap->frame.width);
                const float fh = static_cast<float>(snap->frame.height);
                if (std::abs(ref.w - fw) > 0.5f || std::abs(ref.h - fh) > 0.5f) {
                    sx = ref.w / fw;
                    sy = ref.h / fh;
                }
            }
        }
        for (const auto& node : b.window_surfaces(ref.windowId))
            appendSurfaceNode(node, wx, wy, outLayers, leased, sx, sy);
    }
    if (parts & render::kClientLayersAbove) {
        for (const auto& u : b.unmanaged_surfaces()) {
            brocompositor::wl::SurfaceNode node;
            node.surface = u.surface;
            node.size = brocompositor::Size{u.rect.width, u.rect.height};
            appendSurfaceNode(node, static_cast<float>(u.rect.x), static_cast<float>(u.rect.y), outLayers, leased);
        }
        appendLayerShell(Layer::Top, outLayers, leased);
        appendLayerShell(Layer::Overlay, outLayers, leased);
    }
    return leased;
#else
    (void)windows;
    (void)parts;
    (void)outLayers;
    return {};
#endif
}

bool WaylandCompositor::acquireDragIcon(float px, float py, std::vector<render::UILayer>& outLayers,
                                        std::vector<LeasedSurfaceFrame>& leased, DragIconPixels& pixels) {
#if BRO_HAVE_WAYLAND_SERVER
    if (!backend_) return false;
    const auto node = backend_->drag_icon();
    if (!node) {
        dragIconSurface_ = 0;
        dragIconPixels_.clear();
        return false;
    }
    auto surface = backend_->surface(node->surface);
    if (!surface) return false;
    const float x = px + static_cast<float>(node->offset.x), y = py + static_cast<float>(node->offset.y);
    auto frame = surface->acquire();
    if (!frame) return false;
    auto img = surface->image(frame->image_id);
    if (img && img->type == brocompositor::ImageHandleType::DmaBuf) {
        // Emit directly from the already-acquired frame (no release + re-acquire).
        brocompositor::wl::SurfaceNode iconNode{node->surface, {}, node->size, false};
        render::UILayer layer = buildClientQuad(iconNode, x, y, img->width, img->height, 1.0f, 1.0f);
        const render::LayerQuad placedQuad = layer.quad;
        layer.content = buildDmabufSource(*img, *frame);
        outLayers.push_back(std::move(layer));
        LeasedSurfaceFrame lf;
        lf.surfaceId = static_cast<uint32_t>(node->surface);
        lf.monitorId = monitorForQuad(*backend_, placedQuad);
        lf.surface = std::move(surface);
        lf.frame = *frame;
        leased.push_back(std::move(lf));
        return true;
    }
    const bool shm = img && isShmBgra(*img);
    std::vector<uint8_t> tmp;
    if (shm && (dragIconSurface_ != node->surface || dragIconSequence_ != frame->sequence) &&
        readShmImage(*img, tmp)) {
        dragIconPixels_.swap(tmp);
        dragIconSurface_ = node->surface;
        dragIconSequence_ = frame->sequence;
        dragIconW_ = static_cast<int>(img->width);
        dragIconH_ = static_cast<int>(img->height);
    }
    surface->release(*frame);
    surface->presented_on(brocompositor::kNoMonitor, 0);
    if (!shm || dragIconSurface_ != node->surface || dragIconPixels_.empty()) return false;
    pixels.x = x;
    pixels.y = y;
    pixels.w = static_cast<float>(node->size.width > 0 ? node->size.width : dragIconW_);
    pixels.h = static_cast<float>(node->size.height > 0 ? node->size.height : dragIconH_);
    pixels.pixelW = dragIconW_;
    pixels.pixelH = dragIconH_;
    pixels.bgra = &dragIconPixels_;
    pixels.key = (static_cast<uint64_t>(node->surface) << 40) ^ dragIconSequence_;
    return true;
#else
    (void)px;
    (void)py;
    (void)outLayers;
    (void)leased;
    (void)pixels;
    return false;
#endif
}

bool WaylandCompositor::acquireClientCursor(CursorPixels& pixels) {
#if BRO_HAVE_WAYLAND_SERVER
    if (!backend_ || isDragActive()) return false;
    const auto c = backend_->cursor();
    if (c.hidden || c.surface == brocompositor::wl::kNoSurface) {
        cursorSurface_ = 0;
        cursorPixels_.clear();
        return false;
    }
    auto surface = backend_->surface(c.surface);
    if (!surface) return false;
    auto frame = surface->acquire();
    if (!frame) return false;
    auto img = surface->image(frame->image_id);
    const bool shm = img && isShmBgra(*img);
    std::vector<uint8_t> tmp;
    if (shm && (cursorSurface_ != c.surface || cursorSequence_ != frame->sequence) &&
        readShmImage(*img, tmp)) {
        cursorPixels_.swap(tmp);
        cursorSurface_ = c.surface;
        cursorSequence_ = frame->sequence;
        cursorW_ = static_cast<int>(img->width);
        cursorH_ = static_cast<int>(img->height);
    }
    surface->release(*frame);
    surface->presented_on(brocompositor::kNoMonitor, 0);
    if (!shm || cursorSurface_ != c.surface || cursorPixels_.empty()) return false;
    const auto st = surface->state();
    pixels.w = static_cast<float>(st.size.width > 0 ? st.size.width : cursorW_);
    pixels.h = static_cast<float>(st.size.height > 0 ? st.size.height : cursorH_);
    pixels.hotX = static_cast<float>(c.hotspot.x);
    pixels.hotY = static_cast<float>(c.hotspot.y);
    pixels.pixelW = cursorW_;
    pixels.pixelH = cursorH_;
    pixels.bgra = &cursorPixels_;
    pixels.key = (static_cast<uint64_t>(c.surface) << 40) ^ cursorSequence_;
    return true;
#else
    (void)pixels;
    return false;
#endif
}

}  // namespace bro::compositor
