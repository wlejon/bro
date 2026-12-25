#pragma once

// navigator.mediaDevices, getUserMedia's microphones and setSinkId
// (docs/media-devices-api.js): js/media_devices.js over `__bro_media`
// (host_media_devices.cpp).

#include "bronze_host/host_builder.h"

namespace bro::bronze_host {

/// `__bro_media`'s part about audio devices.
void addDeviceHooks(ObjectBuilder& b);
/// The microphones and meters open for the page: its devices are let go.
void closeInputs();

/// `bro.audio.inputLevel`.
void installAudioInputApi(ObjectBuilder& audioObj);

/// Headless `audioDevices(list)`: the devices of the null audio system from
/// now on (broaudio/null_audio.h), an array of {id, name, kind, isDefault,
/// tone, gain, noise, hears, hearsGain, hearsDelay}; none for null.
Value setTestAudioDevices(Value list);
/// Headless `audioDevicePeak(id)`: the largest sample such an output played
/// since it was last asked.
double testAudioDevicePeak(const std::string& id);

}  // namespace bro::bronze_host
