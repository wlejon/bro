#pragma once

// The listener's audio output settings (docs/settings.md "Audio output"):
// the `audio.*` keys that drive broaudio's output stage (sound groups,
// correction and tone equalizers, hearing compensation, stereo, crossfeed,
// night mode, leveller, output gain, limiter mode), and which of them an app
// lets apply (bro.json "audioOutput", bro.audio.output.allow).

#include "engine/audio_output_policy.h"

#include <broaudio/mix/output_stage.h>

#include <string>
#include <string_view>
#include <vector>

namespace bro::engine {

class Settings;

/// Each `audio.*` output key and its engine default, as the settings hold
/// them (text).
struct AudioOutputKey {
    const char* key;
    const char* fallback;
};
const std::vector<AudioOutputKey>& audioOutputKeys();

/// Put the output keys' defaults in the settings' engine layer.
void defineAudioOutputDefaults(Settings& settings);

/// The output stage's config from the settings, as far as `policy` lets
/// them apply. `base` supplies what is the app's (the limiter's on, ceiling
/// and release).
broaudio::OutputConfig buildOutputConfig(const Settings& settings, const AudioOutputPolicy& policy,
                                         const broaudio::OutputConfig& base);

/// A curve from its JSON form: {on, preamp, bands: [{type, freq, gain, q,
/// slope, channel, on}]}, or the bands array alone. Unknown band fields are
/// ignored, bad ones skipped.
broaudio::EqCurve curveFromJson(const util::JsonValue& v);
std::string curveToJson(const broaudio::EqCurve& c);

/// A parametric EQ in Equalizer APO's text form (what AutoEq publishes for
/// headphones: "Preamp: -6.2 dB", "Filter 1: ON PK Fc 105 Hz Gain -2.1 dB
/// Q 0.70", ...). False, with `error` naming the line, when nothing reads.
bool parseParametricEqText(std::string_view text, broaudio::EqCurve& out, std::string& error);

} // namespace bro::engine
