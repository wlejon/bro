#pragma once

// The viewer's choices over every scene's own render settings (the Video
// panel's Quality and Comfort, engine/video_output.cpp builds it from the
// graphics.quality.* and graphics.comfort.* settings). One for the process:
// every scene in every realm is drawn for the same viewer. SceneRenderer's
// getters and SceneGraph's projection read it, so what the app set is kept
// and comes back when the viewer hands a choice back to it.

#include <cstdint>

namespace bro::scene {

struct QualityOverride {
    // Each: -1 the app's own, 0 off, 1 on.
    int ssao = -1;
    int reflections = -1;
    int bounce = -1;
    int dither = -1;
    int lensEffects = -1;      // depth of field and tilt-shift (only "off" is a choice)
    // Antialiasing: -1 the app's own, else one of these.
    enum Aa { AaApp = -1, AaOff = 0, AaFxaa = 1, AaTemporal = 2, AaMsaa2 = 3, AaMsaa4 = 4, AaMsaa8 = 5 };
    int antialiasing = AaApp;
    float temporalScale = 0.0f;      // > 0: temporal upsampling's scale (0.5 - 1), with temporal AA
    float sharpness = -1.0f;         // >= 0: temporal AA's sharpening (0 - 1)
    float resolution = 1.0f;         // scales the app's render scale (0.25 - 2 after)
    int shadowTaps = -1;             // > 0: the shadow filter's taps (1, 3, 5)
    int shadowCoarser = 0;           // levels coarser than a texel a pixel the shadows are drawn
    float shadowThrift = 1.0f;       // ShadowPages::setThrift
    float contactShadows = -1.0f;    // >= 0: contact shadow length in pixels (0 off)
    float bloom = 1.0f;              // scales the app's bloom (0 off)
    bool rayTracing = true;          // ray-traced lighting and reflections where the GPU has them
    float frameBudgetMs = 0.0f;      // > 0: the frame's GPU target in place of the app's
    float fovScale = 1.0f;           // scales a perspective camera's vertical field of view

    static int pick(int choice, int app) { return choice < 0 ? app : choice; }
};

const QualityOverride& qualityOverride();
/// Grows each time it is set.
uint64_t qualityOverrideGeneration();
void setQualityOverride(const QualityOverride& q);

} // namespace bro::scene
