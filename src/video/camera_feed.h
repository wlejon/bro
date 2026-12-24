#pragma once
// A camera's pictures, or ones a program makes in a camera's place, handed to
// whoever listens on the thread they come on. bro.camera is one listener; a
// tracker is another, and never waits for the page.

#include <brovideo/camera.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::video {

class CameraFeed {
public:
    using Listener = std::function<void(const brovideo::CameraFrame&)>;

    // Opens a camera; takes as long as the camera does (up to a second or
    // so), so not on the page's thread. Null with *err.
    static std::shared_ptr<CameraFeed> open(const brovideo::CameraConfig& config, std::string* err);
    // One whose pictures come from feed().
    static std::shared_ptr<CameraFeed> made();
    ~CameraFeed() { close(); }

    // From the next picture on; the call is on the camera's thread (feed()'s
    // caller, for a made one) and holds up the next picture.
    int listen(Listener fn);
    // No call of it is running or comes once this returns. Not from a listener.
    void unlisten(int id);

    // A picture of RGBA8 rows, taken at `taken_ns` on the steady clock (0: now).
    void feed(const uint8_t* rgba, uint32_t width, uint32_t height, int64_t taken_ns = 0);

    // The newest picture's particulars (no pixels); index counts from 0. False
    // before the first.
    bool newest(brovideo::CameraFrame& out) const;
    // A rectangle of the newest picture as RGBA8, clipped to it; `out` says
    // which picture, and x, y, width, height what was read.
    bool read(uint32_t& x, uint32_t& y, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba,
              brovideo::CameraFrame& out) const;

    // Null for a made one, and once closed.
    [[nodiscard]] brovideo::Camera* camera() const { return camera_.get(); }
    // Stops the pictures and lets the camera go. Not from a listener.
    void close();

private:
    CameraFeed() = default;
    void deliver(const brovideo::CameraFrame& frame);

    std::mutex listeners_m_;  // held through the calls
    std::vector<std::pair<int, Listener>> listeners_;
    int next_id_ = 1;
    uint64_t fed_ = 0;
    std::vector<uint8_t> fed_nv12_;

    mutable std::mutex newest_m_;
    brovideo::CameraFrame newest_;  // its planes in newest_nv12_
    std::vector<uint8_t> newest_nv12_, back_nv12_;

    std::unique_ptr<brovideo::Camera> camera_;
};

}  // namespace bro::video
