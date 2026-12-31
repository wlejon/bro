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
    // Boxes taken away as a whole, down to the floor: the building the eye
    // itself is in, whose walls the cone leaves beside it, and the one it left.
    static constexpr int kBoxes = 4;
    struct Box {
        double at[3] = {0, 0, 0};  // its middle, in the world
        float half[3] = {0, 0, 0};
        float yaw = 0.0f;          // turned as a node's rotationY
        float gone = 0.0f;         // how much of it goes, 0..1; 0: no box
    } boxes[kBoxes];               // those there are come first
};

}  // namespace bro::scene
