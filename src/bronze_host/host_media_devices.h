#pragma once

// navigator.mediaDevices, getUserMedia's microphones and setSinkId
// (docs/media-devices-api.js): js/media_devices.js over `__bro_media`
// (host_media_devices.cpp).

#include "bronze_host/host_builder.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::bronze_host {

/// `__bro_media`'s part about audio devices.
void addDeviceHooks(ObjectBuilder& b);
/// The microphones and meters open for the page: its devices are let go.
void closeInputs();
/// The sound of an open one (`openInput`), from the thread it is made on, until
/// `detachInput` of what this returns. 0: there is none.
uint64_t hearInput(int id, std::function<void(const float* samples, int frames, int channels, int rate)> sink);

/// `bro.audio.inputLevel`.
void installAudioInputApi(ObjectBuilder& audioObj);

/// Headless `audioDevices(list)`: the devices of the null audio system from
/// now on (broaudio/null_audio.h), an array of {id, name, kind, isDefault,
/// tone, gain, noise, hears, hearsGain, hearsDelay}; none for null.
Value setTestAudioDevices(Value list);
/// Headless `audioDevicePeak(id)`: the largest sample such an output played
/// since it was last asked.
double testAudioDevicePeak(const std::string& id);
/// Headless `audioDeviceClock()`: the seconds these devices run by.
double testAudioDeviceClock();
/// Headless `audioDeviceSound(id, from, seconds)`: what such an output played
/// from then on, at 48 kHz; at most a second, and no longer ago than that.
std::vector<float> testAudioDeviceSound(const std::string& id, double from, double seconds);

}  // namespace bro::bronze_host
