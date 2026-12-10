#include "scene/vulkan/draw/node_motion.h"

#include "scene/vulkan/frame/scene_frame.h"

#include <cstring>

namespace bro::scene::vk {

namespace {

constexpr size_t kRows = 12;           // floats a matrix: three rows
constexpr uint32_t kPruneEvery = 256;  // renders

void writeRows(const bromath::Mat4& m, float* out) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) out[r * 4 + c] = m.at(r, c);
}

}  // namespace

bool NodeMotion::note(const SceneFrame& frame, uint32_t nodeId, const bromath::Mat4& world, const float* palette,
                      size_t bones, std::vector<float>& then) {
    const uint32_t render = frame.view.frameIndex;
    if (render - pruned_ >= kPruneEvery) {
        std::erase_if(records_, [&](const auto& r) { return render - r.second.render > 1; });
        pruned_ = render;
    }

    Record& rec = records_[nodeId];
    const size_t floats = (bones ? bones : 1) * kRows;
    const bool fresh = rec.now.empty();
    if (fresh || rec.render != render) {
        // Two renders apart (hidden between, or just made): it came from nowhere.
        const bool known = !fresh && render - rec.render == 1 && rec.now.size() == floats;
        std::swap(rec.now, rec.then);
        rec.now.resize(floats);
        if (bones) {
            for (size_t b = 0; b < bones; ++b) {
                bromath::Mat4 m;
                std::memcpy(m.data, palette + b * 16, sizeof(m.data));
                writeRows(bromath::mmul(world, m), rec.now.data() + b * kRows);
            }
        } else {
            writeRows(world, rec.now.data());
        }
        if (known) {
            // The world's origin may have been moved under everything.
            for (int a = 0; a < 3; ++a) {
                const float shift = static_cast<float>(rec.origin[a] - frame.view.origin[a]);
                if (shift == 0.0f) continue;
                for (size_t i = 0; i < floats; i += kRows) rec.then[i + a * 4 + 3] += shift;
            }
        } else {
            rec.then = rec.now;
        }
        rec.moved = known && std::memcmp(rec.then.data(), rec.now.data(), floats * sizeof(float)) != 0;
        rec.render = render;
        rec.origin = frame.view.origin;
    }
    if (!rec.moved && !bones) return false;
    then = rec.then;
    const float eye[3] = {frame.view.eye.x, frame.view.eye.y, frame.view.eye.z};
    for (size_t i = 0; i < then.size(); i += kRows)
        for (int a = 0; a < 3; ++a) then[i + a * 4 + 3] -= eye[a];
    return rec.moved;
}

}  // namespace bro::scene::vk
