#pragma once

// speechSynthesis (js/speech_synthesis.js) over the system's voices
// (platform/speech.h): an utterance is rendered to samples on a thread of its
// own, played as a clip of the engine's audio, and its boundary events come
// from where that clip is. With the null audio backend it runs as ever and
// nothing is heard.

namespace bro::bronze_host {

// When the page next has a speech event to be given, ms from now; infinity
// with nothing being said.
double speechDueInMs();

void installSpeechSynthesisModule();

}  // namespace bro::bronze_host
