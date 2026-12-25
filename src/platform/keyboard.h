#pragma once
// The keyboard as a seat has it: the active layout and the modifier state.
// Key events themselves arrive through EventLoop (or the DRM input path) in
// the key model of platform/keys.h.

#include "platform/keys.h"

#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace bro::platform {

/// What a key types: its Unicode code point; for a dead key, the accent it
/// puts on the next one.
struct TypedKey {
    uint32_t character = 0;
    bool dead = false;
};

class Keyboard {
public:
    virtual ~Keyboard() = default;

    /// The modifiers held right now.
    virtual KeyMods modState() = 0;

    /// The Keycode a key event for `scancode` carries in the active layout:
    /// the unshifted meaning, modifiers ignored.
    virtual Keycode eventKeycode(Scancode scancode) = 0;

    /// What `scancode` types in the active layout with `mods` held (Shift,
    /// Caps, AltGr pick the level): the shifted character of a text key.
    virtual Keycode layoutKeycode(Scancode scancode, KeyMods mods) = 0;

    /// The character `scancode` types in the active layout with `mods` held, as
    /// the layout has it (layoutKeycode bends a letter or a digit to where a
    /// shortcut is looked for). AltGr where it types nothing is let go of. None
    /// for a key that types nothing, and from a keyboard with no layout to ask.
    virtual std::optional<TypedKey> typedKey(Scancode, KeyMods) { return std::nullopt; }

    /// The key that produces `key` in the active layout, with the modifiers
    /// it needs in `mods` when given.
    virtual Scancode scancodeFromKey(Keycode key, KeyMods* mods = nullptr) = 0;
};

/// Keyboard::scancodeFromKey for a layout read through layoutKeycode: the key
/// that types `key` unshifted, else shifted, else where US-QWERTY has it.
Scancode findKeyInLayout(Keyboard& layout, Keycode key, KeyMods* mods);

/// The offscreen window system's keyboard with a layout of the caller's: each
/// key's characters plain, with Shift, with AltGr and with both (character 0:
/// nothing). A key not in it, and every key when it is empty, is US-QWERTY's.
using KeyLayout = std::unordered_map<Scancode, std::array<TypedKey, 4>>;
void setOffscreenKeyLayout(KeyLayout layout);

/// The active WindowSystem's keyboard.
Keyboard& keyboard();

} // namespace bro::platform
