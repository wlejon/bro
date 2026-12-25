#pragma once

// The operating system's voices, for speechSynthesis
// (bronze_host/host_speech_synthesis.h).
//
// Windows (SAPI) and macOS (AVSpeechSynthesizer) render an utterance to
// samples, which bro mixes with everything else it plays. Linux's
// speech-dispatcher only speaks aloud by itself, so there the voice is started
// and stopped here and says what it has come to (speaksItself).

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::platform::speech {

struct Voice {
    std::string id;
    std::string name;
    std::string lang;  // BCP 47, "en-US"
    bool isDefault = false;
};

struct Request {
    std::string text;     // UTF-8
    std::string voice;    // a Voice's id; "" for the first of `lang`, or the default
    std::string lang;
    double rate = 1.0;    // 0.1 to 10
    double pitch = 1.0;   // 0 to 2
    double volume = 1.0;  // 0 to 1; only where the system speaks itself
};

/// Where a word or sentence begins: `seconds` into the samples, and which part
/// of the text it is, in UTF-16 units.
struct Boundary {
    double seconds = 0;
    uint32_t index = 0, length = 0;
    bool sentence = false;
};

struct Rendered {
    std::vector<float> samples;  // mono
    int sampleRate = 0;
    std::vector<Boundary> boundaries;
};

/// The installed voices; empty when the system has none. May take a while:
/// not for the page's thread. Neither is render().
std::vector<Voice> voices();

/// Speaks `request` into samples. False with nothing rendered; `cancelled`,
/// set from another thread, ends it early.
bool render(const Request& request, Rendered& out, const std::atomic<bool>& cancelled);

/// For the page's thread, often, while a render() goes on elsewhere: macOS hands
/// samples over on the main thread's run loop, which only a window's event loop
/// runs by itself. True where it is needed.
bool pump();

/// The system speaks by itself, and render() is of no use.
bool speaksItself();
/// Starts speaking, one utterance at a time. False when there is no speaker.
bool speak(uint64_t id, const Request& request);
void stop();
void pause();
void resume();
struct Spoken {
    enum class What : uint8_t { Began, Word, Ended, Stopped } what = What::Began;
    uint64_t id = 0;
    uint32_t index = 0, length = 0;  // Word
};
/// What the speaker reported since the last call, oldest first.
std::vector<Spoken> takeSpoken();

/// The words of a UTF-8 text: where each is, in bytes and in UTF-16 units.
struct Word {
    size_t byte = 0, bytes = 0;
    uint32_t index = 0, length = 0;
};
std::vector<Word> wordsOf(const std::string& text);

/// The voice `request` asks for, of `all`: by id, else by language ("en-GB",
/// else any "en"), else the default. Null when `all` is empty.
const Voice* chooseVoice(const std::vector<Voice>& all, const Request& request);

}  // namespace bro::platform::speech
