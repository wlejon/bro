#pragma once
// One report of a pointing device, as finely as it gives them: what a
// pointer event's pressure and tilt come from, and getCoalescedEvents().

#include <cstdint>

namespace bro::platform {

struct PointerSample {
    enum class Device : uint8_t { Mouse, Pen, Touch };
    Device device = Device::Mouse;
    bool eraser = false;              // the pen's other end, or its eraser button
    double time = 0;                  // ms, on a clock of the device's own
    float x = 0, y = 0;               // window coordinates
    float pressure = -1;              // 0..1; below 0 where the device has none
    float tiltX = 0, tiltY = 0;       // degrees from upright, -90..90
    float twist = 0;                  // degrees clockwise about the pen's axis, 0..359
    float tangentialPressure = 0;     // an airbrush's wheel, -1..1
};

}  // namespace bro::platform
