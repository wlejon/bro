#pragma once

namespace bro::scene {

/// How a scene is drawn rather than shown as it would look (scene.setDrawn):
/// what the camera block hands the lighting (common/gbuffer.bk's painted,
/// scene::drawn_edge), the lines (lighting/deferred.bk) and the brush
/// (post/postfx.bk).
struct DrawnLook {
    bool on = false;
    float edge = 0.03f;                       // how wide the edge between light and shade is
    float flat = 0.30f;                       // how little the shade turns with a surface, 0..1
    float shade[3] = {1.16f, 1.28f, 1.62f};   // what the shade is tinted by
    float skin[3] = {1.95f, 1.42f, 1.40f};    // what it is tinted by on skin, where light goes round
    float rim = 0.55f;                        // how strong the light along the edge of a form is, 0 for none
    float rich = 1.22f;                       // how much fuller colours are (1: as they are)
    float lines = 1.0f;                       // how strong lines are, 0 for none
    float line[3] = {0.20f, 0.15f, 0.17f};    // what a line leaves of the colour under it
    float lineReach = 110.0f;                 // how far from the eye the last of them is gone
    float brush = 0.0f;                       // the brush colours are laid with, in pixels, 0 for none
};

}  // namespace bro::scene
