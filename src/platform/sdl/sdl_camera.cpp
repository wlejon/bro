#include "platform/camera.h"
#include "util/log.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <mutex>

namespace bro::platform {

struct CameraCapture::Impl {
    SDL_Camera* cam = nullptr;
    bool holdsSubsystem = false;
};

namespace {

std::mutex s_camSubsysMu;
int s_camSubsysRefs = 0;
bool s_camSubsysOwned = false;

bool acquireCameraSubsystem(bool& heldFlag) {
    if (heldFlag) return true;
    std::lock_guard<std::mutex> lock(s_camSubsysMu);
    if (s_camSubsysRefs == 0) {
        if (SDL_WasInit(SDL_INIT_CAMERA) & SDL_INIT_CAMERA) {
            s_camSubsysOwned = false;
        } else {
            if (!SDL_InitSubSystem(SDL_INIT_CAMERA)) return false;
            s_camSubsysOwned = true;
        }
    }
    ++s_camSubsysRefs;
    heldFlag = true;
    return true;
}

void releaseCameraSubsystem(bool& heldFlag) {
    if (!heldFlag) return;
    std::lock_guard<std::mutex> lock(s_camSubsysMu);
    heldFlag = false;
    if (s_camSubsysRefs > 0 && --s_camSubsysRefs == 0 && s_camSubsysOwned) {
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
        s_camSubsysOwned = false;
    }
}

const char* cameraPositionName(SDL_CameraPosition pos) {
    switch (pos) {
    case SDL_CAMERA_POSITION_FRONT_FACING: return "front";
    case SDL_CAMERA_POSITION_BACK_FACING:  return "back";
    default: return "unknown";
    }
}

} // namespace

CameraCapture::CameraCapture() : impl_(new Impl()) {}

CameraCapture::~CameraCapture() {
    stop();
    releaseCameraSubsystem(impl_->holdsSubsystem);
    delete impl_;
}

bool CameraCapture::available() {
    return true;
}

std::vector<CameraDeviceInfo> CameraCapture::enumerateDevices() {
    std::vector<CameraDeviceInfo> out;
    bool held = false;
    if (!acquireCameraSubsystem(held)) return out;

    int count = 0;
    SDL_CameraID* ids = SDL_GetCameras(&count);
    if (ids && count > 0) {
        out.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            CameraDeviceInfo info;
            info.id = static_cast<uint32_t>(ids[i]);
            const char* name = SDL_GetCameraName(ids[i]);
            info.name = name ? name : ("Camera " + std::to_string(i));
            info.position = cameraPositionName(SDL_GetCameraPosition(ids[i]));
            out.push_back(std::move(info));
        }
    }
    if (ids) SDL_free(ids);
    releaseCameraSubsystem(held);
    return out;
}

bool CameraCapture::start(const CameraConfig& cfg, std::string* errOut) {
    stop();
    live_ = cfg.live;
    hasFrame_ = false;
    nextIndex_ = 0;
    dropped_ = 0;
    latest_ = {};

    if (!cfg.live) {
        deviceName_ = "virtual-dataset-feed";
        latest_.width = cfg.width > 0 ? cfg.width : 512;
        latest_.height = cfg.height > 0 ? cfg.height : 512;
        active_ = true;
        return true;
    }

    if (!acquireCameraSubsystem(impl_->holdsSubsystem)) {
        if (errOut) *errOut = std::string("SDL camera init failed: ") + SDL_GetError();
        return false;
    }

    SDL_CameraID targetId = static_cast<SDL_CameraID>(cfg.deviceId);
    if (targetId == 0) {
        int count = 0;
        SDL_CameraID* ids = SDL_GetCameras(&count);
        if (ids && count > 0) targetId = ids[0];
        if (ids) SDL_free(ids);
    }
    if (targetId == 0) {
        if (errOut) *errOut = "No camera devices available";
        return false;
    }

    SDL_CameraSpec desired{};
    desired.format = SDL_PIXELFORMAT_RGBA32;
    desired.width = cfg.width > 0 ? cfg.width : 640;
    desired.height = cfg.height > 0 ? cfg.height : 480;
    desired.framerate_numerator = cfg.fps > 0 ? cfg.fps : 30;
    desired.framerate_denominator = 1;

    impl_->cam = SDL_OpenCamera(targetId, &desired);
    if (!impl_->cam) {
        if (errOut) *errOut = std::string("SDL_OpenCamera failed: ") + SDL_GetError();
        return false;
    }

    const char* name = SDL_GetCameraName(targetId);
    deviceName_ = name ? name : "Camera";
    SDL_CameraSpec actual{};
    if (SDL_GetCameraFormat(impl_->cam, &actual)) {
        latest_.width = actual.width;
        latest_.height = actual.height;
    }
    active_ = true;
    return true;
}

void CameraCapture::stop() {
    if (impl_ && impl_->cam) {
        SDL_CloseCamera(impl_->cam);
        impl_->cam = nullptr;
    }
    active_ = false;
    live_ = false;
    hasFrame_ = false;
    latest_.rgba.clear();
}

bool CameraCapture::poll() {
    if (!active_ || !live_ || !impl_ || !impl_->cam) return false;

    Uint64 tsNs = 0;
    SDL_Surface* surf = SDL_AcquireCameraFrame(impl_->cam, &tsNs);
    if (!surf) return false;

    SDL_Surface* rgbaSurf = surf;
    bool converted = false;
    if (surf->format != SDL_PIXELFORMAT_RGBA32) {
        rgbaSurf = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
        converted = true;
    }

    bool ok = false;
    if (rgbaSurf && rgbaSurf->w > 0 && rgbaSurf->h > 0 && rgbaSurf->pixels) {
        const int w = rgbaSurf->w;
        const int h = rgbaSurf->h;
        const size_t rowBytes = static_cast<size_t>(w) * 4;
        latest_.width = w;
        latest_.height = h;
        latest_.timestampMs = static_cast<double>(tsNs) / 1e6;
        latest_.index = ++nextIndex_;
        latest_.rgba.resize(rowBytes * static_cast<size_t>(h));

        const auto* src = static_cast<const uint8_t*>(rgbaSurf->pixels);
        for (int y = 0; y < h; ++y) {
            std::memcpy(latest_.rgba.data() + static_cast<size_t>(y) * rowBytes,
                        src + static_cast<size_t>(y) * static_cast<size_t>(rgbaSurf->pitch),
                        rowBytes);
        }
        hasFrame_ = true;
        ok = true;
    } else {
        ++dropped_;
    }

    if (converted && rgbaSurf) SDL_DestroySurface(rgbaSurf);
    SDL_ReleaseCameraFrame(impl_->cam, surf);
    return ok;
}

bool CameraCapture::feed(const uint8_t* rgba, int width, int height, double timestampMs) {
    if (!active_ || live_ || !rgba || width <= 0 || height <= 0) return false;
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    latest_.width = width;
    latest_.height = height;
    latest_.timestampMs = timestampMs;
    latest_.index = ++nextIndex_;
    latest_.rgba.resize(bytes);
    std::memcpy(latest_.rgba.data(), rgba, bytes);
    hasFrame_ = true;
    return true;
}

CameraStats CameraCapture::stats() const {
    CameraStats s;
    s.framesDelivered = nextIndex_;
    s.framesDropped = dropped_;
    s.width = latest_.width;
    s.height = latest_.height;
    s.live = live_;
    s.active = active_;
    s.deviceName = deviceName_;
    return s;
}

} // namespace bro::platform
