#pragma once

// Unified 4D physical-world perceptual critic (`bro.eye.world`):
// combines GPU-grounded radiometry, reflection plausibility, 3D surface-anchored
// temporal stability (ViewInspector + full-res 16x16 tile flicker), and
// cross-modal audio-visual coherence (WorldAcoustics + bro.ear.spatial).

#include "eye/eye_types.h"

#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace bro::scene { class SceneGraph; }
namespace bro::engine { class Engine; }

namespace bro::eye {

struct EyeWorldOptions {
    int frames = 8;                     // temporal frames to capture (1 disables temporal check)
    double dtMs = 16.67;                // tick step between temporal frames (ms)
    bool checkRadiometry = true;
    bool checkReflections = true;
    bool checkAudio = true;

    // Optional stereo/mono audio clip for binaural azimuth & AV-sync checks.
    std::vector<float> audioSamples;
    int audioSampleRate = 0;
    int audioChannels = 0;

    // Optional world-space sound source position for azimuth/occlusion checks.
    bool hasExpectedAudioPos = false;
    float expectedAudioPos[3] = {0.0f, 0.0f, 0.0f};

    // Optional per-frame step callback (invoked before renderForRead on frames 1..N-1).
    std::function<void(int frameIndex, double dtMs)> onStep;
};

struct EyeWorldRadiometry {
    bool analyzed = false;
    double skyRatio = 0.0;
    double surfaceMeanL = 0.0;
    double unlitShadowFloor = 0.0;      // 5th-percentile Oklab L on surfaces
    double fireflyRatio = 0.0;          // fraction of isolated >6x median bright pixels
    bool enclosed = false;
    bool lightLeakSuspected = false;
};

struct EyeWorldReflections {
    bool analyzed = false;
    double glossyPixelShare = 0.0;      // roughness < 0.35 share of surface pixels
    double plausibilityScore = 1.0;     // 0..1 3D reflected-ray plausibility
    double screenEdgeSmearScore = 0.0;  // 0..1 outer-border glossy discontinuity
};

struct EyeWorldTemporal {
    bool analyzed = false;
    int framesCaptured = 0;
    double maxCameraTravel = 0.0;
    double maxCameraTurnDeg = 0.0;
    double staticSurfaceLumaChange = 0.0;
    double staticSurfaceLumaMovedShare = 0.0;
    double normalStabilityDeg = 0.0;
    double disocclusionShare = 0.0;
    double flickerScore = 0.0;
    double tileFlickerMax = 0.0;
    double tileFlickerP95 = 0.0;
    int hotTileCount = 0;
    EyeRect worstTileRect{};
};

struct EyeWorldAudioVisual {
    bool analyzed = false;
    std::string environment = "open";
    double reverbSend = 0.0;
    double roofShelter = 0.0;
    int activeSpatialSources = 0;
    bool enclosureMatch = true;
    bool occlusionMatch = true;
    bool azimuthTested = false;
    bool azimuthMatch = true;
    double expectedAzimuthDeg = std::numeric_limits<double>::quiet_NaN();
    double measuredAzimuthDeg = std::numeric_limits<double>::quiet_NaN();
    double iacc = 0.0;
    double ildDb = 0.0;
    double itdSec = 0.0;
    double alignedCentroidHz = 0.0;
    double avSyncOffsetMs = std::numeric_limits<double>::quiet_NaN();
};

struct EyeWorldResult {
    bool ok = true;
    double score = 100.0;
    int errorCount = 0;
    int warningCount = 0;
    int width = 0;
    int height = 0;
    EyeWorldRadiometry radiometry;
    EyeWorldReflections reflections;
    EyeWorldTemporal temporal;
    EyeWorldAudioVisual audiovisual;
    std::vector<EyeIssue> issues;
};

EyeWorldResult auditWorld(scene::SceneGraph& graph, engine::Engine* eng,
                          const EyeWorldOptions& opts = {});

} // namespace bro::eye
