#pragma once

// How hard the 3D camera is moving, for the viewer's motion comfort (the
// presenter's vignette and centre dot, engine/viewer_style's motion.* keys).
// Every scene that draws notes its camera; the engine reads the strongest
// once a frame.

#include <bromath/mat.h>
#include <bromath/vec.h>

namespace bro::scene {

struct CameraComfort {
    bool drawing = false;   // a 3D scene drew lately
    float motion = 0.0f;    // 0 still - 1 turning fast or moving fast, smoothed
};

// A scene's camera this frame, `dt` scene seconds after its last frame:
// how fast it turned (radians/s; 2 rad/s counts in full) and moved (m/s;
// 15 m/s in full). A cut (a jump over 20 m in a frame) counts as still.
struct CameraMotionTracker {
    bromath::Vec3 eye{};
    bromath::Vec3 rows[3]{};   // the last view's rotation
    bool primed = false;
    void note(const bromath::Mat4& view, const bromath::Vec3& eye, float dt);
};

// The strongest motion noted since the last call, smoothed (rising in about
// 80 ms, falling over 350 ms of `dt`), and whether any scene drew within the
// last quarter second.
CameraComfort takeCameraComfort(float dt);

} // namespace bro::scene
