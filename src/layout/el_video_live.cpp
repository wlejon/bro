// A media element that shows a MediaStream (srcObject). What the tracks give is
// put in from js/media_play.js; this draws it, says how loud it is, and tells
// the page what a media element tells.

#include "gfx/paint.h"
#include "layout/el_video.h"

#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/live_sound.h"
#include "render/renderer.h"
#include "video/picture.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::layout {

using bromath::cfromColor8;

void ElVideo::beginLive() {
    unload();
    live_ = std::make_unique<Live>();
    hasPicture_ = false;
    pendingLoadStart_ = pendingLoadedMetadata_ = pendingCanPlayThrough_ = true;
    if (elem_ && elem_->hasAttribute("muted")) muted_ = true;
}

void ElVideo::endLive() {
    if (live_) unload();
}

void ElVideo::showLive(std::shared_ptr<const bro::video::Picture> picture) {
    if (!live_ || !picture || picture->width <= 0 || picture->height <= 0) return;
    const bool resized = !hasPicture_ || picture->width != intrinsicWidth_ || picture->height != intrinsicHeight_;
    intrinsicWidth_ = picture->width;
    intrinsicHeight_ = picture->height;
    hasPicture_ = live_->video = true;
    live_->picture = std::move(picture);
    live_->rgba.clear();
    ++live_->shown;
    if (resized && elem_) elem_->markLayoutDirty();
}

void ElVideo::hideLive() {
    if (!live_ || !live_->picture) return;
    hasPicture_ = live_->video = false;
    live_->picture.reset();
    live_->rgba.clear();
    invalidateCachedFrame();
    if (elem_) elem_->markLayoutDirty();
}

gfx::ImageRef ElVideo::liveImage() {
    if (!live_ || !live_->picture) return nullptr;
    const auto& picture = live_->picture;
    if (drawnFrame_ != picture || !drawnPicture_) {
        drawnFrame_ = picture;
        if (picture->format == bro::video::PictureFormat::I420) {
            drawnPicture_ = gfx::Image::video(picture->bytes.data(), picture->width, picture->height, picture->colour, picture);
        } else {
            const std::vector<uint8_t> rgba = bro::video::pictureRgba(*picture);
            drawnPicture_ = gfx::Image::copy(rgba.data(), picture->width, picture->height,
                                             static_cast<size_t>(picture->width) * 4, false);
        }
    }
    return drawnPicture_;
}

void ElVideo::drawLive(render::Renderer* renderer, float x, float y, float w, float h, const std::string& objectFit) {
    const auto& picture = live_->picture;
    if (!liveImage()) {
        renderer->fillRect(x, y, w, h, cfromColor8({0, 0, 0, 255}));
        return;
    }
    const float fw = static_cast<float>(picture->width), fh = static_cast<float>(picture->height);
    float dw = w, dh = h;
    if (objectFit != "fill") {
        float scale = 1.0f;
        if (objectFit == "contain") scale = std::min(w / fw, h / fh);
        else if (objectFit == "cover") scale = std::max(w / fw, h / fh);
        else if (objectFit == "scale-down") scale = std::min(1.0f, std::min(w / fw, h / fh));
        dw = fw * scale;
        dh = fh * scale;
        renderer->fillRect(x, y, w, h, cfromColor8({0, 0, 0, 255}));
    }
    const bool clip = dw > w + 0.5f || dh > h + 0.5f;
    if (clip) {
        renderer->save();
        renderer->setClip(x, y, w, h);
    }
    renderer->drawPicture(drawnPicture_, 0.0f, 0.0f, fw, fh, x + (w - dw) * 0.5f, y + (h - dh) * 0.5f, dw, dh);
    if (clip) renderer->restore();
}

void ElVideo::pumpLive() {
    const std::shared_ptr<bool> alive = alive_;
    std::erase_if(live_->sounds, [](const auto& sound) { return sound->closed(); });
    applyAudioVolume();
    for (const auto& sound : live_->sounds) sound->tick();
    if (!elem_) return;

    const auto fire = [&](const char* type) {
        dom::Event evt(type, false, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(elem_, evt);
        return *alive && live_ != nullptr && elem_ != nullptr;
    };

    if (pendingLoadedMetadata_ && isReady()) {
        pendingLoadedMetadata_ = false;
        if (!fire("loadedmetadata") || !fire("durationchange")) return;
    }
    if (pendingCanPlayThrough_ && !pendingLoadedMetadata_) {
        pendingCanPlayThrough_ = false;
        for (const char* type : {"loadeddata", "canplay", "canplaythrough"})
            if (!fire(type)) return;
        if (elem_->hasAttribute("autoplay") && !live_->playing) {
            play();
            if (!fire("play")) return;
        }
    }
    if (pendingPlaying_ && !pendingCanPlayThrough_) {
        pendingPlaying_ = false;
        if (!fire("playing")) return;
    }
    if (live_->playing && std::fabs(live_->time - lastTimeUpdateSec_) >= 0.25) {
        lastTimeUpdateSec_ = live_->time;
        if (!fire("timeupdate")) return;
    }
    if (!live_->over) endedFired_ = false;
    if (live_->over && !endedFired_) {
        endedFired_ = true;
        const bool was = std::exchange(live_->playing, false);
        if (!fire("timeupdate")) return;
        if (was && !fire("pause")) return;
        fire("ended");
    }
}

} // namespace bro::layout
