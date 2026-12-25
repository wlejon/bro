// GPUExternalTexture of a <video> or a VideoFrame. A video's lasts as long as
// its picture: importing the same one again answers the same object, and the
// first turn of the event loop that finds another picture expires it.

#include "bronze_host/webgpu_internal.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_video_frame.h"

#include "dom/element.h"
#include "layout/el_video.h"
#include "video/picture.h"
#include "video/video_pipeline.h"

#include <algorithm>
#include <map>

namespace bro::bronze_host {

namespace {

struct FromVideo {
    ev::Persistent video, wrapper;
    std::shared_ptr<webgpu::GPUExternalTexture> core;
    std::shared_ptr<const void> picture;   // which one it is of
    webgpu::PredefinedColorSpace space = webgpu::PredefinedColorSpace::Srgb;
};
struct FromFrame {
    std::weak_ptr<webgpu::GPUExternalTexture> core;
    std::weak_ptr<const video::Picture> picture;
};
struct Imported {
    std::vector<FromVideo> videos;
    std::vector<FromFrame> frames;
};
// By compartment (their Persistents are let go by gpuForgetExternalTextures).
std::map<uint64_t, Imported>& importedByPage() {
    static auto* const all = new std::map<uint64_t, Imported>;
    return *all;
}
Imported& imported() { return importedByPage()[currentCompartmentId()]; }

/// What tells a video's picture from the one before. Null: it has none.
template <class Video>
std::shared_ptr<const void> pictureOf(Video& video) {
    if (auto* live = video.live()) return live->picture;
    video::VideoPipeline* pipe = video.pipeline();
    if (!pipe) return nullptr;
    const auto lock = pipe->lockCaller();
    if (pipe->currentDevicePicture()) return pipe->currentDevicePicture();
    return pipe->currentI420();
}

bool plain(const util::YuvColour& colour, webgpu::PredefinedColorSpace space) {
    return space == webgpu::PredefinedColorSpace::Srgb && colour.transfer == util::YuvColour::Transfer::Sdr &&
           !colour.wide && colour.depth == 8;
}

/// `rgba`, straight, as an external texture's source; `own` holds what had to be changed.
void useRgba(const uint8_t* rgba, uint32_t width, uint32_t height, bool opaque, webgpu::PredefinedColorSpace space,
             std::vector<uint8_t>& own, webgpu::ExternalTextureSource& out) {
    out.width = width;
    out.height = height;
    out.rgba = rgba;
    const bool p3 = space == webgpu::PredefinedColorSpace::DisplayP3;
    if (opaque && !p3) return;
    own.assign(rgba, rgba + size_t{width} * height * 4);
    if (p3) webgpu::toDisplayP3(own.data(), size_t{width} * height);
    if (!opaque)
        for (size_t i = 0; i < own.size(); i += 4) {
            const uint32_t a = own[i + 3];
            for (size_t c = 0; c < 3; ++c) own[i + c] = static_cast<uint8_t>((own[i + c] * a + 127) / 255);
        }
    out.rgba = own.data();
}

/// A decoded picture's planes, when the GPU can be given them; else false.
bool usePlanes(const video::Picture& p, webgpu::PredefinedColorSpace space, webgpu::ExternalTextureSource& out) {
    if ((p.format != video::PictureFormat::I420 && p.format != video::PictureFormat::NV12) || !plain(p.colour, space))
        return false;
    video::PicturePlane planes[4];
    video::picturePlanes(p.format, p.width, p.height, planes);
    out.width = static_cast<uint32_t>(p.width);
    out.height = static_cast<uint32_t>(p.height);
    out.colour = p.colour;
    out.y = p.bytes.data() + planes[0].offset;
    if (p.format == video::PictureFormat::NV12) {
        out.uv = p.bytes.data() + planes[1].offset;
    } else {
        out.u = p.bytes.data() + planes[1].offset;
        out.v = p.bytes.data() + planes[2].offset;
    }
    return true;
}

template <class Video>
bool useVideo(Video& video, webgpu::PredefinedColorSpace space, std::vector<uint8_t>& own,
              std::shared_ptr<const std::vector<uint8_t>>& held, webgpu::ExternalTextureSource& out) {
    if (auto* live = video.live()) {
        if (!live->picture) return false;
        if (usePlanes(*live->picture, space, out)) return true;
    } else if (video::VideoPipeline* pipe = video.pipeline()) {
        const auto lock = pipe->lockCaller();
        const uint32_t w = static_cast<uint32_t>(pipe->frameWidth()), h = static_cast<uint32_t>(pipe->frameHeight());
        const size_t luma = size_t{w} * h, chroma = (size_t{w} + 1) / 2 * ((size_t{h} + 1) / 2);
        if (plain(pipe->currentColour(), space)) held = pipe->currentI420();
        if (held && luma > 0 && held->size() >= luma + 2 * chroma) {
            out.width = w;
            out.height = h;
            out.colour = pipe->currentColour();
            out.y = held->data();
            out.u = held->data() + luma;
            out.v = held->data() + luma + chroma;
            out.rotation = video.videoRotation();
            return true;
        }
    }
    int w = 0, h = 0;
    const uint8_t* rgba = video.currentFrameRgba(&w, &h);
    if (!rgba || w <= 0 || h <= 0) return false;
    useRgba(rgba, static_cast<uint32_t>(w), static_cast<uint32_t>(h), true, space, own, out);
    out.rotation = video.videoRotation();
    return true;
}

}  // namespace

Value gpuImportExternalTexture(const std::shared_ptr<webgpu::GPUDevice>& device, Value descriptor) {
    const GpuPath call{"importExternalTexture"};
    const GpuDict d(descriptor, call);
    webgpu::ExternalTextureDescriptor out;
    out.label = d.label();
    const Value source = d.need("source");
    const auto space = d.enumeration("colorSpace", webgpu::PredefinedColorSpace::Srgb);
    std::vector<uint8_t> own;

    if (const HostVideoFrame* frame = hostVideoFrameOf(source)) {
        if (!frame->picture) gpuDomError("InvalidStateError", "importExternalTexture: the VideoFrame is closed");
        const video::PictureRef picture = frame->picture;
        if (!frame->whole() || frame->turned() || !usePlanes(*picture, space, out.source)) {
            const gfx::ImageRef& shown = frame->image();
            if (!shown || !shown->pixels())
                gpuDomError("InvalidStateError", "importExternalTexture: the VideoFrame has no pixels");
            useRgba(shown->pixels(), static_cast<uint32_t>(shown->width()), static_cast<uint32_t>(shown->height()),
                    false, space, own, out.source);
        }
        const std::shared_ptr<webgpu::GPUExternalTexture> made = device->importExternalTexture(out);
        imported().frames.push_back({made, picture});
        return gpuWrap<GpuExternalTexture>(made);
    }

    dom::Element* el = hostElementOf(source);
    auto* video = el ? el->videoControl() : nullptr;
    if (!video) gpuTypeError(d.path("source"), "is not an HTMLVideoElement or a VideoFrame");
    std::vector<FromVideo>& videos = imported().videos;
    const std::shared_ptr<const void> now = pictureOf(*video);
    for (const FromVideo& v : videos)
        if (now && v.picture == now && v.space == space && &v.core->device() == device.get() && !v.core->expired() &&
            hostElementOf(v.video.get()) == el)
            return v.wrapper.get();

    std::shared_ptr<const std::vector<uint8_t>> held;
    if (!useVideo(*video, space, own, held, out.source))
        gpuDomError("InvalidStateError", "importExternalTexture: the video has no picture yet");
    FromVideo made;
    made.core = device->importExternalTexture(out);
    made.picture = pictureOf(*video);
    made.space = space;
    made.video.set(source);
    made.wrapper.set(gpuWrap<GpuExternalTexture>(made.core));
    videos.push_back(std::move(made));
    return videos.back().wrapper.get();
}

void gpuExpireExternalTextures() {
    Imported& all = imported();
    if (!all.videos.empty())
        std::erase_if(all.videos, [](const FromVideo& v) {
            dom::Element* el = hostElementOf(v.video.get());
            auto* video = el ? el->videoControl() : nullptr;
            if (video && !v.core->device().lost() && pictureOf(*video) == v.picture) return false;
            v.core->expire();
            return true;
        });
    if (!all.frames.empty())
        std::erase_if(all.frames, [](const FromFrame& f) {
            const std::shared_ptr<webgpu::GPUExternalTexture> core = f.core.lock();
            if (core && !f.picture.expired()) return false;
            if (core) core->expire();
            return true;
        });
}

void gpuForgetExternalTextures(uint64_t compartment) { importedByPage().erase(compartment); }

}  // namespace bro::bronze_host
