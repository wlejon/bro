#include "scene/camera_comfort.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace bro::scene {

namespace {
// The strongest raw motion noted since the engine last read it, and the
// scene time since any scene drew. The engine reads from its frame; scenes
// may note from another thread.
std::atomic<float> s_raw{0.0f};
std::atomic<bool> s_drew{false};
float s_smoothed = 0.0f;
float s_sinceDraw = 1e9f;
} // namespace

void CameraMotionTracker::note(const bromath::Mat4& view, const bromath::Vec3& e, float dt)
{
    // The view's rotation rows; the turn between two frames is the angle of
    // their relative rotation (trace(R1 R0^T) = 1 + 2 cos angle), so a roll
    // or a spin about the line of sight counts as well as a pan.
    bromath::Vec3 r[3];
    for (int i = 0; i < 3; ++i) r[i] = {view.at(i, 0), view.at(i, 1), view.at(i, 2)};
    float raw = 0.0f;
    if (primed && dt > 1e-5f) {
        const float jump = std::sqrt(bromath::vdist2(e, eye));
        const float trace = bromath::vdot(r[0], rows[0]) + bromath::vdot(r[1], rows[1]) + bromath::vdot(r[2], rows[2]);
        const float turn = std::acos(std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f));
        if (jump < 20.0f) raw = std::clamp(turn / dt / 2.0f + jump / dt / 15.0f, 0.0f, 1.0f);
    }
    if (dt > 1e-5f || !primed) {
        eye = e;
        for (int i = 0; i < 3; ++i) rows[i] = r[i];
        primed = true;
    }
    float prev = s_raw.load(std::memory_order_relaxed);
    while (raw > prev && !s_raw.compare_exchange_weak(prev, raw, std::memory_order_relaxed)) {}
    s_drew.store(true, std::memory_order_relaxed);
}

CameraComfort takeCameraComfort(float dt)
{
    const float raw = s_raw.exchange(0.0f, std::memory_order_relaxed);
    const bool drew = s_drew.exchange(false, std::memory_order_relaxed);
    s_sinceDraw = drew ? 0.0f : s_sinceDraw + std::max(dt, 0.0f);
    const float tau = raw > s_smoothed ? 0.08f : 0.35f;
    s_smoothed += (raw - s_smoothed) * (1.0f - std::exp(-std::max(dt, 0.0f) / tau));
    CameraComfort c;
    c.drawing = s_sinceDraw < 0.25f;
    c.motion = c.drawing ? std::clamp(s_smoothed, 0.0f, 1.0f) : 0.0f;
    if (!c.drawing) s_smoothed = 0.0f;
    return c;
}

} // namespace bro::scene
