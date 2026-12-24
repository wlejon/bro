#include "video/camera_feed.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace bro::video {

namespace {

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Full-range BT.709, the colour of each 2x2 block averaged.
void toNv12(const uint8_t* rgba, uint32_t w, uint32_t h, std::vector<uint8_t>& out, uint32_t& stride) {
    stride = (w + 1) & ~1u;
    out.resize(size_t(stride) * h + size_t(stride) * ((h + 1) / 2));
    const auto byte = [](float v) { return uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f)); };
    const auto luma = [](float r, float g, float b) { return 0.2126f * r + 0.7152f * g + 0.0722f * b; };
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* p = rgba + size_t(y) * w * 4;
        uint8_t* o = out.data() + size_t(y) * stride;
        for (uint32_t x = 0; x < w; ++x, p += 4) o[x] = byte(luma(p[0], p[1], p[2]));
        if (w & 1) o[w] = o[w - 1];
    }
    uint8_t* uv = out.data() + size_t(stride) * h;
    for (uint32_t y = 0; y < h; y += 2, uv += stride) {
        for (uint32_t x = 0; x < w; x += 2) {
            float r = 0, g = 0, b = 0;
            for (uint32_t j = 0; j < 2; ++j) {
                for (uint32_t i = 0; i < 2; ++i) {
                    const uint8_t* p = rgba + (size_t(std::min(y + j, h - 1)) * w + std::min(x + i, w - 1)) * 4;
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            }
            r *= 0.25f, g *= 0.25f, b *= 0.25f;
            const float l = luma(r, g, b);
            uv[x] = byte(128.0f + (b - l) / 1.8556f);
            uv[x + 1] = byte(128.0f + (r - l) / 1.5748f);
        }
    }
}

}  // namespace

std::shared_ptr<CameraFeed> CameraFeed::open(const brovideo::CameraConfig& config, std::string* err) {
    std::shared_ptr<CameraFeed> feed(new CameraFeed());
    // (Closing the camera, in ~CameraFeed, ends its calls.)
    feed->camera_ =
        brovideo::open_camera(config, [f = feed.get()](const brovideo::CameraFrame& frame) { f->deliver(frame); }, err);
    return feed->camera_ ? feed : nullptr;
}

std::shared_ptr<CameraFeed> CameraFeed::made() { return std::shared_ptr<CameraFeed>(new CameraFeed()); }

void CameraFeed::close() { camera_.reset(); }

int CameraFeed::listen(Listener fn) {
    std::lock_guard<std::mutex> lk(listeners_m_);
    listeners_.emplace_back(next_id_, std::move(fn));
    return next_id_++;
}

void CameraFeed::unlisten(int id) {
    std::lock_guard<std::mutex> lk(listeners_m_);
    std::erase_if(listeners_, [id](const auto& l) { return l.first == id; });
}

void CameraFeed::feed(const uint8_t* rgba, uint32_t width, uint32_t height, int64_t taken_ns) {
    brovideo::CameraFrame f;
    f.index = fed_++;
    f.width = width;
    f.height = height;
    toNv12(rgba, width, height, fed_nv12_, f.stride);
    f.y = fed_nv12_.data();
    f.uv = f.y + size_t(f.stride) * height;
    f.full_range = f.bt709 = true;
    f.arrived_ns = steadyNs();
    f.taken_ns = taken_ns > 0 ? taken_ns : f.arrived_ns;
    deliver(f);
}

void CameraFeed::deliver(const brovideo::CameraFrame& frame) {
    // Kept first, so a listener that wakes the page finds it there. The copy
    // is made outside the lock: a reader never waits for one.
    const size_t luma = size_t(frame.stride) * frame.height, chroma = size_t(frame.stride) * ((frame.height + 1) / 2);
    back_nv12_.resize(luma + chroma);
    std::memcpy(back_nv12_.data(), frame.y, luma);
    std::memcpy(back_nv12_.data() + luma, frame.uv, chroma);
    {
        std::lock_guard<std::mutex> lk(newest_m_);
        newest_nv12_.swap(back_nv12_);
        newest_ = frame;
        newest_.y = newest_nv12_.data();
        newest_.uv = newest_.y + luma;
    }
    std::lock_guard<std::mutex> lk(listeners_m_);
    for (const auto& [id, fn] : listeners_) fn(frame);
}

bool CameraFeed::newest(brovideo::CameraFrame& out) const {
    std::lock_guard<std::mutex> lk(newest_m_);
    if (!newest_.y) return false;
    out = newest_;
    out.y = out.uv = nullptr;
    return true;
}

bool CameraFeed::read(uint32_t& x, uint32_t& y, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba,
                      brovideo::CameraFrame& out) const {
    std::lock_guard<std::mutex> lk(newest_m_);
    if (!newest_.y) return false;
    x = std::min(x, newest_.width);
    y = std::min(y, newest_.height);
    width = std::min(width, newest_.width - x);
    height = std::min(height, newest_.height - y);
    rgba.resize(size_t(width) * height * 4);
    if (!rgba.empty()) brovideo::camera_to_rgba(newest_, x, y, width, height, rgba.data(), width * 4);
    out = newest_;
    out.y = out.uv = nullptr;
    return true;
}

}  // namespace bro::video
