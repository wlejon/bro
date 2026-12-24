#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bro::scene {
class SceneGraph;
class SceneNode;
}  // namespace bro::scene

namespace bro::eye {

struct EyeWhyReason {
    std::string kind;     // "hidden", "off-screen", "covered", ... (docs/eye-api.js)
    std::string message;  // what is so, with its numbers and names
    std::string node;     // the node it is about, when that is not the one asked of
};

struct EyeWhyResult {
    bool seen = false;       // it changes the picture, by enough to notice
    int pixels = 0;          // the pixels of the picture it changes
    double contrast = 0.0;   // how far it changes them, a mean of Oklab deltaE * 100 (2 is just noticeable)
    int box[4] = {0, 0, 0, 0};  // x, y, width, height of those pixels
    int width = 0, height = 0;  // the picture's
    std::vector<EyeWhyReason> reasons;  // most to blame first; what it is beside when it is seen
};

/// Why `node` (with what is under it) is not seen in the scene's picture from
/// its camera, or how plainly it is. Draws the scene with it, without it and
/// with it alone, and leaves everything as it was.
EyeWhyResult whyUnseen(scene::SceneGraph& graph, scene::SceneNode& node);

}  // namespace bro::eye
