#pragma once

namespace bro::scene {

/// The view kept clear from the eye to a place (scene.setClearView): what
/// stands in a cone round the line between them is dithered away
/// (common/scene.bk's cleared), for every mesh that clears (MeshNode::clears).
struct ClearView {
    float radius = 0.0f;       // the cone's, at the place; 0: off
    double at[3] = {0, 0, 0};  // the place, in the world
    double floor = -1e9;       // nothing below this height is taken away
    float left = 0.1f;         // how much of what is in the way is still seen
};

}  // namespace bro::scene
