#pragma once

// The viewer's video settings over every app (docs/settings.md "Video
// output"): the graphics.picture.*, graphics.colorVision.*,
// graphics.quality.* and graphics.comfort.* keys, and which of them an app
// lets apply (bro.json "videoOutput", bro.video.output.allow). The picture
// and colour vision become the presenter's PictureAdjust (the whole window);
// quality and comfort the scenes' QualityOverride.

#include "engine/video_output_policy.h"
#include "render/vulkan_presenter.h"
#include "scene/quality_override.h"

#include <vector>

namespace bro::engine {

class Settings;

struct VideoOutputKey {
    const char* key;
    const char* fallback;
};
const std::vector<VideoOutputKey>& videoOutputKeys();

/// Put the keys' defaults in the settings' engine layer.
void defineVideoOutputDefaults(Settings& settings);

render::PictureAdjust buildPicture(const Settings& settings, const VideoOutputPolicy& policy);
scene::QualityOverride buildQualityOverride(const Settings& settings, const VideoOutputPolicy& policy);
/// Reduced motion as the page sees it (@media (prefers-reduced-motion)).
bool reducedMotion(const Settings& settings, const VideoOutputPolicy& policy);
/// The frame rate while no window of the app has focus (0: not held back).
double backgroundFps(const Settings& settings);

} // namespace bro::engine
