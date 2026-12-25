// Keys from the seat's XKB keymap in bro's key model (platform/keys.h).
//
// A key's Keycode is what it types in the active layout, with two
// exceptions that keep shortcuts where users look for them: letter keys of a non-Latin
// layout keep their Latin letter, and a number-row key whose unshifted symbol
// is not a digit (AZERTY) reports the digit it types shifted. Keys that type
// nothing (arrows, function keys, the keypad, modifiers) report their scancode.
#include "platform/evdev_keymap.h"
#include "platform/wayland/wayland_backend.h"

#include <array>
#include <iterator>

namespace bro::platform::wl {

namespace {

// Keys whose meaning only a layout gives, beyond the typing block.
bool layoutDefined(Scancode s) {
    return (s >= sc::A && s < sc::CapsLock) || s == sc::NonUsBackslash ||
           (s >= sc::International1 && s <= sc::International9) || (s >= sc::Lang1 && s <= sc::Lang9);
}

}  // namespace

uint32_t browlModifiers(KeyMods mods) {
    uint32_t m = 0;
    if (mods & kmod::Shift) m |= browl::modifier::Shift;
    if (mods & kmod::Ctrl) m |= browl::modifier::Ctrl;
    if (mods & kmod::Alt) m |= browl::modifier::Alt;
    if (mods & kmod::Gui) m |= browl::modifier::Logo;
    if (mods & kmod::Caps) m |= browl::modifier::CapsLock;
    if (mods & kmod::Num) m |= browl::modifier::NumLock;
    if (mods & kmod::Mode) m |= browl::modifier::AltGr;
    if (mods & kmod::Level5) m |= browl::modifier::Level5;
    return m;
}

uint32_t evdevKeyFromScancode(Scancode scancode) {
    static const std::array<uint16_t, sc::Count> table = [] {
        std::array<uint16_t, sc::Count> t{};
        // Low codes win: a scancode several evdev keys map to is the first.
        for (uint32_t key = 767; key > 0; --key) {
            const Scancode s = evdevKeyToScancode(key);
            if (s > 0 && s < sc::Count) t[static_cast<size_t>(s)] = static_cast<uint16_t>(key);
        }
        return t;
    }();
    if (scancode <= 0 || scancode >= sc::Count) return 0;
    return table[static_cast<size_t>(scancode)];
}

Keycode layoutKeycode(const browl::Keymap* keymap, Scancode scancode, KeyMods mods) {
    if (!keymap || !layoutDefined(scancode)) return defaultKeyFromScancode(scancode, mods);
    const uint32_t key = evdevKeyFromScancode(scancode);
    if (!key) return defaultKeyFromScancode(scancode, mods);

    const uint32_t bm = browlModifiers(mods);
    const auto typed = [&](uint32_t held) { return browl::Keymap::keysym_to_utf32(keymap->keysym(key, held)); };
    return keycodeOfTyped(scancode, mods, typed(bm), typed(bm | browl::modifier::Shift));
}

std::optional<TypedKey> typedKey(const browl::Keymap& keymap, Scancode scancode, KeyMods mods) {
    const uint32_t key = layoutDefined(scancode) ? evdevKeyFromScancode(scancode) : 0;
    if (!key) return std::nullopt;
    const uint32_t held = browlModifiers(static_cast<KeyMods>(mods & ~(kmod::Ctrl | kmod::Alt | kmod::Gui)));
    const uint32_t keysym = keymap.keysym(key, held);
    // The dead keysyms, as X11 numbers them: dead_grave to dead_horn, then
    // rarer ones, which are the dotted circle accents are shown on.
    constexpr uint32_t kDeadFirst = 0xFE50, kDeadLast = 0xFE93;
    constexpr uint16_t kAccents[] = {'`',   0xB4,  '^',  '~',   0xAF,  0x2D8,  0x2D9,  0xA8,  0x2DA, 0x2DD,
                                     0x2C7, 0xB8, 0x2DB, 0x37A, 0x309B, 0x309C, 0x323, 0x309, 0x31B};
    if (keysym >= kDeadFirst && keysym <= kDeadLast) {
        const uint32_t i = keysym - kDeadFirst;
        return TypedKey{i < std::size(kAccents) ? kAccents[i] : 0x25CCu, true};
    }
    const uint32_t c = browl::Keymap::keysym_to_utf32(keysym);
    if (c < 0x20 || c == 0x7F) return std::nullopt;
    return TypedKey{c, false};
}

}  // namespace bro::platform::wl
