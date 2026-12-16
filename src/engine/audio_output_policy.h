#pragma once

// Which parts of the listener's audio output an app lets apply (bro.json
// "audioOutput", bro.audio.output.allow; docs/settings.md "Audio output").

#include <string>
#include <string_view>

namespace bro::util { struct JsonValue; }

namespace bro::engine {

/// A part an app turns off is as if the listener had it off, while the app
/// runs; the listener's settings are kept.
struct AudioOutputPolicy {
    bool groups = true;       // group volumes, mutes and equalizers
    bool eq = true;           // the tone equalizer
    bool correction = true;   // headphone / speaker correction
    bool hearing = true;      // hearing compensation, mono, balance
    bool spatial = true;      // stereo width, channel swap, crossfeed
    bool dynamics = true;     // night mode, leveller

    /// The parts by name, in this order.
    static constexpr const char* kParts[] = {"groups", "eq", "correction", "hearing", "spatial", "dynamics"};
    bool* part(std::string_view name);
    bool part(std::string_view name) const;
};

/// bro.json's "audioOutput": true; false or "exact" (the app's own sound
/// exactly: groups, eq, spatial and dynamics off, while correction and
/// hearing, the listener's headphones and ears, stay); "none" (everything
/// off); or an object of parts ({"dynamics": false}). False with `error` set
/// on a value of the wrong shape.
bool parseAudioOutputPolicy(const util::JsonValue& v, AudioOutputPolicy& out, std::string& error);

} // namespace bro::engine
