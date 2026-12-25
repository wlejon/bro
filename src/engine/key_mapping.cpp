#include "engine/key_mapping.h"

#include "platform/keyboard.h"
#include "platform/keys.h"

namespace bro::engine {

namespace {

// The keys past the HID keyboard page (consumer keys) and the volume keys.
// Their `key` and `code` are the same name in UI Events, except where noted.
struct NamedKey {
    platform::Scancode scancode;
    const char* key;
    const char* code;
};

constexpr NamedKey kNamedKeys[] = {
    {platform::sc::Mute, "AudioVolumeMute", "AudioVolumeMute"},
    {platform::sc::VolumeUp, "AudioVolumeUp", "AudioVolumeUp"},
    {platform::sc::VolumeDown, "AudioVolumeDown", "AudioVolumeDown"},
    {platform::sc::Sleep, "Standby", "Sleep"},
    {platform::sc::Wake, "WakeUp", "WakeUp"},
    {platform::sc::MediaPlay, "MediaPlay", "MediaPlay"},
    {platform::sc::MediaPause, "MediaPause", "MediaPause"},
    {platform::sc::MediaRecord, "MediaRecord", "MediaRecord"},
    {platform::sc::MediaFastForward, "MediaFastForward", "MediaFastForward"},
    {platform::sc::MediaRewind, "MediaRewind", "MediaRewind"},
    {platform::sc::MediaNextTrack, "MediaTrackNext", "MediaTrackNext"},
    {platform::sc::MediaPreviousTrack, "MediaTrackPrevious", "MediaTrackPrevious"},
    {platform::sc::MediaStop, "MediaStop", "MediaStop"},
    {platform::sc::MediaEject, "Eject", "Eject"},
    {platform::sc::MediaPlayPause, "MediaPlayPause", "MediaPlayPause"},
    {platform::sc::MediaSelect, "LaunchMediaPlayer", "MediaSelect"},
    {platform::sc::AcSearch, "BrowserSearch", "BrowserSearch"},
    {platform::sc::AcHome, "BrowserHome", "BrowserHome"},
    {platform::sc::AcBack, "BrowserBack", "BrowserBack"},
    {platform::sc::AcForward, "BrowserForward", "BrowserForward"},
    {platform::sc::AcStop, "BrowserStop", "BrowserStop"},
    {platform::sc::AcRefresh, "BrowserRefresh", "BrowserRefresh"},
    {platform::sc::AcBookmarks, "BrowserFavorites", "BrowserFavorites"},
};

const char* mediaKeyName(int32_t keycode) {
    for (const auto& k : kNamedKeys) {
        if (platform::keycodeFromScancode(k.scancode) == keycode) return k.key;
    }
    return nullptr;
}

const char* mediaCodeName(int32_t scancode) {
    for (const auto& k : kNamedKeys) {
        if (k.scancode == scancode) return k.code;
    }
    return nullptr;
}

std::string utf8Of(uint32_t c) {
    std::string s;
    if (c < 0x800) {
        s += static_cast<char>(0xC0 | (c >> 6));
    } else {
        if (c < 0x10000) {
            s += static_cast<char>(0xE0 | (c >> 12));
        } else {
            s += static_cast<char>(0xF0 | (c >> 18));
            s += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        }
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    }
    s += static_cast<char>(0x80 | (c & 0x3F));
    return s;
}

std::string characterText(uint32_t c) { return c < 0x80 ? std::string(1, static_cast<char>(c)) : utf8Of(c); }

// The capital of a letter keyboards have on a key: Latin-1, Greek, Cyrillic.
uint32_t upperOf(uint32_t c) {
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 0x20;
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 0x20;
    if (c >= 0x430 && c <= 0x44F) return c - 0x20;
    if (c >= 0x450 && c <= 0x45F) return c - 0x50;
    return c;
}

}  // namespace

std::string keycodeToWebKey(int32_t keycode, int mod)
{
    // Special keys (with platform::kScancodeMask = 0x40000000)
    switch (keycode) {
        case platform::kc::Return:    return "Enter";
        case platform::kc::Escape:    return "Escape";
        case platform::kc::Backspace: return "Backspace";
        case platform::kc::Tab:       return "Tab";
        case platform::kc::Space:     return " ";
        case platform::kc::Delete:    return "Delete";
        case platform::kc::Insert:    return "Insert";
        case platform::kc::Home:      return "Home";
        case platform::kc::End:       return "End";
        case platform::kc::PageUp:    return "PageUp";
        case platform::kc::PageDown:  return "PageDown";
        case platform::kc::Right:     return "ArrowRight";
        case platform::kc::Left:      return "ArrowLeft";
        case platform::kc::Down:      return "ArrowDown";
        case platform::kc::Up:        return "ArrowUp";
        case platform::kc::F1:  return "F1";  case platform::kc::F2:  return "F2";
        case platform::kc::F3:  return "F3";  case platform::kc::F4:  return "F4";
        case platform::kc::F5:  return "F5";  case platform::kc::F6:  return "F6";
        case platform::kc::F7:  return "F7";  case platform::kc::F8:  return "F8";
        case platform::kc::F9:  return "F9";  case platform::kc::F10: return "F10";
        case platform::kc::F11: return "F11"; case platform::kc::F12: return "F12";
        case platform::kc::LShift: case platform::kc::RShift: return "Shift";
        case platform::kc::LCtrl:  case platform::kc::RCtrl:  return "Control";
        case platform::kc::LAlt:   case platform::kc::RAlt:   return "Alt";
        case platform::kc::LGui:   case platform::kc::RGui:   return "Meta";
        case platform::kc::Mode:       return "AltGraph";
        case platform::kc::CapsLock:   return "CapsLock";
        case platform::kc::NumLockClear: return "NumLock";
        case platform::kc::ScrollLock: return "ScrollLock";
        case platform::kc::Pause:     return "Pause";
        case platform::kc::PrintScreen: return "PrintScreen";
        case platform::kc::Menu:      return "ContextMenu";
        case platform::kc::Application: return "ContextMenu";
        // Keypad: the character it types (the Mac keypad has no NumLock, and
        // key events carry these keycodes whatever the NumLock state).
        case platform::kc::KpEnter:    return "Enter";
        case platform::kc::KpDivide:   return "/";
        case platform::kc::KpMultiply: return "*";
        case platform::kc::KpMinus:    return "-";
        case platform::kc::KpPlus:     return "+";
        case platform::kc::KpPeriod:   return ".";
        case platform::kc::KpEquals:   return "=";
        case platform::kc::Kp0: return "0";
        case platform::kc::Kp1: return "1"; case platform::kc::Kp2: return "2";
        case platform::kc::Kp3: return "3"; case platform::kc::Kp4: return "4";
        case platform::kc::Kp5: return "5"; case platform::kc::Kp6: return "6";
        case platform::kc::Kp7: return "7"; case platform::kc::Kp8: return "8";
        case platform::kc::Kp9: return "9";
        default: break;
    }

    // Media, volume and browser keys: the names UI Events KeyboardEvent key
    // Values gives them (and Chromium reports).
    if (const char* named = mediaKeyName(keycode)) return named;

    // Printable ASCII characters
    if (keycode >= 'a' && keycode <= 'z') {
        bool shift = (mod & platform::kmod::Shift) != 0;
        char c = shift ? (char)(keycode - 32) : (char)keycode;
        return std::string(1, c);
    }
    if (keycode >= '0' && keycode <= '9') {
        // Handle shift+digit for symbols
        if (mod & platform::kmod::Shift) {
            const char* symbols = ")!@#$%^&*(";
            return std::string(1, symbols[keycode - '0']);
        }
        return std::string(1, (char)keycode);
    }

    // Punctuation
    switch (keycode) {
        case platform::kc::Minus:         return (mod & platform::kmod::Shift) ? "_" : "-";
        case platform::kc::Equals:        return (mod & platform::kmod::Shift) ? "+" : "=";
        case platform::kc::LeftBracket:   return (mod & platform::kmod::Shift) ? "{" : "[";
        case platform::kc::RightBracket:  return (mod & platform::kmod::Shift) ? "}" : "]";
        case platform::kc::Backslash:     return (mod & platform::kmod::Shift) ? "|" : "\\";
        case platform::kc::Semicolon:     return (mod & platform::kmod::Shift) ? ":" : ";";
        case platform::kc::Apostrophe:    return (mod & platform::kmod::Shift) ? "\"" : "'";
        case platform::kc::Grave:         return (mod & platform::kmod::Shift) ? "~" : "`";
        case platform::kc::Comma:         return (mod & platform::kmod::Shift) ? "<" : ",";
        case platform::kc::Period:        return (mod & platform::kmod::Shift) ? ">" : ".";
        case platform::kc::Slash:         return (mod & platform::kmod::Shift) ? "?" : "/";
        default: break;
    }

    // A key of another layout: the character it types (ö, ж).
    if (keycode >= 0x80 && keycode < 0x110000)
        return utf8Of(mod & platform::kmod::Shift ? upperOf(static_cast<uint32_t>(keycode)) : static_cast<uint32_t>(keycode));
    if (keycode > 0x20 && keycode < 0x7f) return std::string(1, static_cast<char>(keycode));
    return "Unidentified";
}

std::string webKeyOfEvent(int32_t keycode, int32_t scancode, int mod)
{
    platform::Keyboard& keyboard = platform::keyboard();
    // Another keycode is input that brings its own layout (a remote viewer's,
    // a tool's).
    if (scancode > 0 && keyboard.eventKeycode(scancode) == keycode) {
        if (const auto typed = keyboard.typedKey(scancode, static_cast<platform::KeyMods>(mod)))
            return typed->dead ? std::string("Dead") : characterText(typed->character);
    }
    return keycodeToWebKey(keycode, mod);
}

std::vector<std::pair<std::string, std::string>> writingKeys()
{
    platform::Keyboard& keyboard = platform::keyboard();
    std::vector<std::pair<std::string, std::string>> keys;
    const auto add = [&](platform::Scancode s) {
        const auto typed = keyboard.typedKey(s, platform::kmod::None);
        const int32_t c = typed ? static_cast<int32_t>(typed->character) : keyboard.layoutKeycode(s, platform::kmod::None);
        if (c > 0x20 && c != 0x7F && c < 0x110000) keys.emplace_back(scancodeToWebCode(s), characterText(static_cast<uint32_t>(c)));
    };
    for (platform::Scancode s = platform::sc::A; s <= platform::sc::Digit0; ++s) add(s);
    for (platform::Scancode s = platform::sc::Minus; s <= platform::sc::Slash; ++s)
        if (s != platform::sc::NonUsHash) add(s);  // Backslash by another name
    for (platform::Scancode s : {platform::sc::NonUsBackslash, platform::sc::International1, platform::sc::International3})
        add(s);
    return keys;
}

std::string scancodeToWebCode(int32_t scancode)
{
    // Letters (platform::sc::A=4 through platform::sc::Z=29)
    if (scancode >= 4 && scancode <= 29) {
        char c = 'A' + (char)(scancode - 4);
        return std::string("Key") + c;
    }
    // Digits (platform::sc::Digit1=30 through platform::sc::Digit0=39)
    if (scancode >= 30 && scancode <= 39) {
        char c = (scancode == 39) ? '0' : (char)('1' + (scancode - 30));
        return std::string("Digit") + c;
    }

    switch (scancode) {
        case 40: return "Enter";
        case 41: return "Escape";
        case 42: return "Backspace";
        case 43: return "Tab";
        case 44: return "Space";
        case 45: return "Minus";
        case 46: return "Equal";
        case 47: return "BracketLeft";
        case 48: return "BracketRight";
        case 49: return "Backslash";
        case 50: return "Backslash";  // ISO keyboards: the key left of Enter
        case 51: return "Semicolon";
        case 52: return "Quote";
        case 53: return "Backquote";
        case 54: return "Comma";
        case 55: return "Period";
        case 56: return "Slash";
        case 57: return "CapsLock";
        case 58: return "F1";  case 59: return "F2";
        case 60: return "F3";  case 61: return "F4";
        case 62: return "F5";  case 63: return "F6";
        case 64: return "F7";  case 65: return "F8";
        case 66: return "F9";  case 67: return "F10";
        case 68: return "F11"; case 69: return "F12";
        case 70: return "PrintScreen";
        case 71: return "ScrollLock";
        case 72: return "Pause";
        case 73: return "Insert";
        case 74: return "Home";
        case 75: return "PageUp";
        case 76: return "Delete";
        case 77: return "End";
        case 78: return "PageDown";
        case 79: return "ArrowRight";
        case 80: return "ArrowLeft";
        case 81: return "ArrowDown";
        case 82: return "ArrowUp";
        case 83: return "NumLock";
        case 84: return "NumpadDivide";
        case 85: return "NumpadMultiply";
        case 86: return "NumpadSubtract";
        case 87: return "NumpadAdd";
        case 88: return "NumpadEnter";
        case 99: return "NumpadDecimal";
        case 100: return "IntlBackslash";
        case 101: return "ContextMenu";
        case 103: return "NumpadEqual";
        case 133: return "NumpadComma";
        case 135: return "IntlRo";
        case 136: return "KanaMode";
        case 137: return "IntlYen";
        case 138: return "Convert";
        case 139: return "NonConvert";
        case 144: return "Lang1";
        case 145: return "Lang2";
        // Modifiers, in USB HID's order: LCTRL, LSHIFT, LALT, LGUI,
        // then the right-hand four. GUI is the Windows key / Command (⌘),
        // which the web calls Meta.
        case 224: return "ControlLeft";
        case 225: return "ShiftLeft";
        case 226: return "AltLeft";
        case 227: return "MetaLeft";
        case 228: return "ControlRight";
        case 229: return "ShiftRight";
        case 230: return "AltRight";
        case 231: return "MetaRight";
        default: break;
    }
    // Numpad digits (platform::sc::Kp1=89 through platform::sc::Kp0=98)
    if (scancode >= 89 && scancode <= 98) {
        char c = (scancode == 98) ? '0' : (char)('1' + (scancode - 89));
        return std::string("Numpad") + c;
    }
    // F13..F24 (platform::sc::F13=104 through platform::sc::F24=115)
    if (scancode >= 104 && scancode <= 115) {
        return "F" + std::to_string(13 + (scancode - 104));
    }
    if (const char* named = mediaCodeName(scancode)) return named;
    return "Unknown" + std::to_string(scancode);
}

bool webKeyToKeycode(const std::string& name, int32_t& keycode, int32_t& scancode)
{
    if (name.empty()) return false;
    // A code name first ("KeyA", "MediaPlayPause", "ArrowLeft", ...): the
    // physical key, and the key it types unshifted.
    for (int32_t sc = 1; sc < platform::sc::Count; ++sc) {
        if (scancodeToWebCode(sc) != name) continue;
        scancode = sc;
        keycode = platform::defaultKeyFromScancode(sc);
        return true;
    }
    // A single character types itself.
    if (name.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(name[0]);
        keycode = (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
        scancode = 0;
        return true;
    }
    // A key name ("Enter", "MediaTrackNext", "AudioVolumeUp", "Shift"): the
    // first scancode whose keycode names it.
    for (int32_t sc = 1; sc < platform::sc::Count; ++sc) {
        const int32_t kc = platform::defaultKeyFromScancode(sc);
        if (kc == 0 || keycodeToWebKey(kc, 0) != name) continue;
        scancode = sc;
        keycode = kc;
        return true;
    }
    return false;
}

} // namespace bro::engine
