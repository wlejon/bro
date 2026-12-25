#pragma once

namespace bro::bronze_host {

/// Gives broaudio's AudioWorklet what it needs of bro: reading a module's
/// file, a realm with brokit's web APIs, compiling the module, and structured
/// clone (broaudio/audio_worklet_host.h). Process-wide, once.
void installAudioWorkletHost();

}  // namespace bro::bronze_host
