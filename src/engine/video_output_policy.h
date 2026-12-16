#pragma once

// Which parts of the viewer's video settings an app lets apply (bro.json
// "videoOutput", bro.video.output.allow; docs/settings.md "Video output").

#include <string>
#include <string_view>

namespace bro::util { struct JsonValue; }

namespace bro::engine {

/// A part an app turns off is as if the viewer had it at its default, while
/// the app runs; the viewer's settings are kept.
struct VideoOutputPolicy {
    bool picture = true;       // brightness, contrast, gamma, saturation, white balance, sharpening, inversion
    bool colorVision = true;   // colour-vision correction or simulation
    bool quality = true;       // the scenes' antialiasing, resolution, shadows, lighting, effects
    bool comfort = true;       // field of view, lens effects, reduced motion

    static constexpr const char* kParts[] = {"picture", "colorVision", "quality", "comfort"};
    bool* part(std::string_view name);
    bool part(std::string_view name) const;
};

/// bro.json's "videoOutput": true; false or "exact" (the app's own look
/// exactly: picture and quality off, while colour vision and comfort, the
/// viewer's eyes and stomach, stay); "none" (everything off); or an object
/// of parts ({"quality": false}). False with `error` set on a value of the
/// wrong shape.
bool parseVideoOutputPolicy(const util::JsonValue& v, VideoOutputPolicy& out, std::string& error);

} // namespace bro::engine
