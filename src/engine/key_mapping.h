#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace bro::engine {

/// Map a keycode + modifier state (platform/keys.h) to a standard web
/// KeyboardEvent.key value.
std::string keycodeToWebKey(int32_t keycode, int mod);

/// The KeyboardEvent.key of a key event: the character the active layout has on
/// that key with `mod` held ("Dead" for a dead key), where the event's keycode
/// is the layout's own; else keycodeToWebKey.
std::string webKeyOfEvent(int32_t keycode, int32_t scancode, int mod);

/// The keys that write (UI Events KeyboardEvent code's writing system keys),
/// each `code` with the character it types unshifted in the active layout.
std::vector<std::pair<std::string, std::string>> writingKeys();

/// Map a scancode (platform/keys.h) to a standard web KeyboardEvent.code value.
std::string scancodeToWebCode(int32_t scancode);

/// The inverse, for scripted input: a KeyboardEvent.code name ("KeyA",
/// "MediaPlayPause"), a KeyboardEvent.key name ("Enter", "MediaTrackNext",
/// "AudioVolumeUp") or a single character, to the keycode and scancode a key
/// event for it carries on a US layout. A character's scancode is left 0 for
/// the caller to look up. False when nothing has that name.
bool webKeyToKeycode(const std::string& name, int32_t& keycode, int32_t& scancode);

} // namespace bro::engine
