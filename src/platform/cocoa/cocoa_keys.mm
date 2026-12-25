// The keyboard on macOS: virtual key codes to HID scancodes, the active
// layout's keycodes, the modifiers, and the keyboard grab.
#include "platform/cocoa/cocoa_window.h"

#import <Carbon/Carbon.h>
#import <IOKit/hidsystem/IOLLEvent.h>

#include <array>

namespace bro::platform::cocoa {

namespace {

std::array<bool, sc::Count> g_down{};  // the keys the page was told are down

// By virtual key code (Carbon's kVK_*). On an ISO keyboard 10 and 50 are the
// other way round (scancodeOf).
constexpr Scancode kScancodes[128] = {
    sc::A, sc::S, sc::D, sc::F, sc::H, sc::G, sc::Z, sc::X, sc::C, sc::V,                                     // 0
    sc::NonUsBackslash, sc::B, sc::Q, sc::W, sc::E, sc::R, sc::Y, sc::T, sc::Digit1, sc::Digit2,              // 10
    sc::Digit3, sc::Digit4, sc::Digit6, sc::Digit5, sc::Equals, sc::Digit9, sc::Digit7, sc::Minus,            // 20
    sc::Digit8, sc::Digit0,
    sc::RightBracket, sc::O, sc::U, sc::LeftBracket, sc::I, sc::P, sc::Return, sc::L, sc::J, sc::Apostrophe,  // 30
    sc::K, sc::Semicolon, sc::Backslash, sc::Comma, sc::Slash, sc::N, sc::M, sc::Period, sc::Tab, sc::Space,  // 40
    sc::Grave, sc::Backspace, sc::KpEnter, sc::Escape, sc::RGui, sc::LGui, sc::LShift, sc::CapsLock,          // 50
    sc::LAlt, sc::LCtrl,
    sc::RShift, sc::RAlt, sc::RCtrl, sc::Unknown /* fn */, sc::F17, sc::KpPeriod, sc::Unknown,                // 60
    sc::KpMultiply, sc::Unknown, sc::KpPlus,
    sc::Unknown, sc::NumLockClear, sc::VolumeUp, sc::VolumeDown, sc::Mute, sc::KpDivide, sc::KpEnter,         // 70
    sc::Unknown, sc::KpMinus, sc::F18,
    sc::F19, sc::KpEquals, sc::Kp0, sc::Kp1, sc::Kp2, sc::Kp3, sc::Kp4, sc::Kp5, sc::Kp6, sc::Kp7,            // 80
    sc::F20, sc::Kp8, sc::Kp9, sc::International3, sc::International1, sc::KpComma, sc::F5, sc::F6, sc::F7,   // 90
    sc::F3,
    sc::F8, sc::F9, sc::Lang2, sc::F11, sc::Lang1,                                                            // 100
    // F13 to F15, where a PC keyboard has PrintScreen, ScrollLock and Pause.
    sc::PrintScreen, sc::F16, sc::ScrollLock, sc::Unknown, sc::F10,
    sc::Application, sc::F12, sc::Unknown, sc::Pause, sc::Insert, sc::Home, sc::PageUp, sc::Delete, sc::F4,   // 110
    sc::End,
    sc::F2, sc::PageDown, sc::F1, sc::Left, sc::Right, sc::Down, sc::Up, sc::Power,                           // 120
};

bool isoKeyboard() { return KBGetLayoutType(LMGetKbdType()) == kKeyboardISO; }

Scancode scancodeOf(unsigned short code) {
    if (code >= 128) return sc::Unknown;
    if ((code == kVK_ISO_Section || code == kVK_ANSI_Grave) && isoKeyboard())
        return code == kVK_ISO_Section ? sc::Grave : sc::NonUsBackslash;
    return kScancodes[code];
}

// The virtual key code of a key whose meaning the layout gives; -1 for any
// other.
int typingCodeOf(Scancode s) {
    const bool typing = (s >= sc::A && s < sc::CapsLock) || s == sc::NonUsBackslash || s == sc::International1 ||
                        s == sc::International3;
    if (!typing) return -1;
    if (s == sc::NonUsHash) s = sc::Backslash;
    if ((s == sc::Grave || s == sc::NonUsBackslash) && isoKeyboard())
        return s == sc::Grave ? int(kVK_ISO_Section) : int(kVK_ANSI_Grave);
    for (int code = 0; code < 128; ++code)
        if (kScancodes[code] == s) return code;
    return -1;
}

// The active layout's table, kept until the user changes the layout.
class Layout {
public:
    Layout() {
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), this,
                                        [](CFNotificationCenterRef, void* self, CFNotificationName, const void*,
                                           CFDictionaryRef) { static_cast<Layout*>(self)->m_stale = true; },
                                        kTISNotifySelectedKeyboardInputSourceChanged, nullptr,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
    }

    // Whether a key is a dead one.
    bool dead(int code, KeyMods mods) {
        const auto* layout = table();
        if (!layout) return false;
        UInt32 state = 0;
        if (mods & kmod::Shift) state |= shiftKey >> 8;
        if (mods & kmod::Caps) state |= alphaLock >> 8;
        if (mods & kmod::Mode) state |= optionKey >> 8;
        UInt32 kept = 0;
        UniChar out[8] = {};
        UniCharCount n = 0;
        return UCKeyTranslate(layout, static_cast<UInt16>(code), kUCKeyActionDown, state, LMGetKbdType(), 0, &kept, 8,
                              &n, out) == noErr && n == 0 && kept != 0;
    }

    // What a key types, 0 for nothing; a dead key is the accent it stands for.
    uint32_t typed(int code, KeyMods mods) {
        const auto* layout = table();
        if (!layout) return 0;
        UInt32 state = 0;
        if (mods & kmod::Shift) state |= shiftKey >> 8;
        if (mods & kmod::Caps) state |= alphaLock >> 8;
        if (mods & kmod::Mode) state |= optionKey >> 8;
        UInt32 dead = 0;
        UniChar out[8] = {};
        UniCharCount n = 0;
        if (UCKeyTranslate(layout, static_cast<UInt16>(code), kUCKeyActionDown, state, LMGetKbdType(),
                           kUCKeyTranslateNoDeadKeysMask, &dead, 8, &n, out) != noErr || n == 0)
            return 0;
        if (n >= 2 && CFStringIsSurrogateHighCharacter(out[0]) && CFStringIsSurrogateLowCharacter(out[1]))
            return CFStringGetLongCharacterForSurrogatePair(out[0], out[1]);
        return out[0];
    }

private:
    const UCKeyboardLayout* table() {
        if (m_stale) {
            m_stale = false;
            // An input method's own table, else (one that has none) the
            // layout it types Latin with.
            for (TISInputSourceRef (*copy)() : {TISCopyCurrentKeyboardLayoutInputSource,
                                                TISCopyCurrentASCIICapableKeyboardLayoutInputSource}) {
                TISInputSourceRef source = copy();
                if (!source) continue;
                m_data = (__bridge NSData*)TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData);
                CFRelease(source);
                if (m_data) break;
            }
        }
        return static_cast<const UCKeyboardLayout*>(m_data.bytes);
    }

    NSData* m_data = nil;
    bool m_stale = true;
};

Layout& layout() {
    static Layout l;
    return l;
}

struct Modifier {
    Scancode scancode;
    KeyMods mod;
    NSUInteger device;  // this key's own bit in the event's flags
    NSEventModifierFlags either;
};
constexpr Modifier kModifiers[] = {
    {sc::LShift, kmod::LShift, NX_DEVICELSHIFTKEYMASK, NSEventModifierFlagShift},
    {sc::RShift, kmod::RShift, NX_DEVICERSHIFTKEYMASK, NSEventModifierFlagShift},
    {sc::LCtrl, kmod::LCtrl, NX_DEVICELCTLKEYMASK, NSEventModifierFlagControl},
    {sc::RCtrl, kmod::RCtrl, NX_DEVICERCTLKEYMASK, NSEventModifierFlagControl},
    {sc::LAlt, kmod::LAlt, NX_DEVICELALTKEYMASK, NSEventModifierFlagOption},
    {sc::RAlt, kmod::RAlt, NX_DEVICERALTKEYMASK, NSEventModifierFlagOption},
    {sc::LGui, kmod::LGui, NX_DEVICELCMDKEYMASK, NSEventModifierFlagCommand},
    {sc::RGui, kmod::RGui, NX_DEVICERCMDKEYMASK, NSEventModifierFlagCommand},
};

NSUInteger deviceBits(NSEventModifierFlags either) {
    NSUInteger bits = 0;
    for (const Modifier& m : kModifiers)
        if (m.either == either) bits |= m.device;
    return bits;
}

// The modifiers an event's flags hold. An event another program made may say
// only "Shift", not which: the left one.
KeyMods modsOf(NSEventModifierFlags flags) {
    KeyMods mods = kmod::None;
    bool left = true;  // kModifiers alternates
    for (const Modifier& m : kModifiers) {
        if ((flags & m.either) && ((flags & m.device) || (left && !(flags & deviceBits(m.either))))) mods |= m.mod;
        left = !left;
    }
    if (flags & NSEventModifierFlagCapsLock) mods |= kmod::Caps;
    return mods;
}

class CocoaKeyboard final : public Keyboard {
public:
    KeyMods modState() override { return modsOf(NSEvent.modifierFlags); }

    Keycode eventKeycode(Scancode scancode) override { return layoutKeycode(scancode, kmod::None); }

    Keycode layoutKeycode(Scancode scancode, KeyMods mods) override {
        const int code = typingCodeOf(scancode);
        if (code < 0) return defaultKeyFromScancode(scancode, mods);
        return keycodeOfTyped(scancode, mods, layout().typed(code, mods),
                              layout().typed(code, static_cast<KeyMods>(mods | kmod::LShift)));
    }

    // Option is what AltGr is elsewhere, except in a shortcut.
    std::optional<TypedKey> typedKey(Scancode scancode, KeyMods mods) override {
        const int code = typingCodeOf(scancode);
        if (code < 0) return std::nullopt;
        KeyMods level = mods & (kmod::Shift | kmod::Caps | kmod::Mode);
        if ((mods & kmod::Alt) && !(mods & (kmod::Gui | kmod::Ctrl))) level |= kmod::Mode;
        TypedKey key{layout().typed(code, level), false};
        if (key.character < 0x20 && (level & kmod::Mode)) {
            level = static_cast<KeyMods>(level & ~kmod::Mode);
            key.character = layout().typed(code, level);
        }
        if (key.character < 0x20 || key.character == 0x7F) return std::nullopt;
        key.dead = layout().dead(code, level);
        return key;
    }

    Scancode scancodeFromKey(Keycode key, KeyMods* mods) override { return findKeyInLayout(*this, key, mods); }
};

void postKey(uint32_t window, Scancode s, bool down, bool repeat, KeyMods mods) {
    if (s == sc::Unknown || (!down && !g_down[static_cast<size_t>(s)])) return;
    g_down[static_cast<size_t>(s)] = down;
    Event e{};
    e.kind = down ? Event::Kind::KeyDown : Event::Kind::KeyUp;
    e.window = window;
    e.a = keyboard().eventKeycode(s);
    e.b = s;
    e.mods = mods;
    e.repeat = repeat;
    post(std::move(e));
}

void flagsChanged(uint32_t window, NSEvent* event) {
    const NSEventModifierFlags flags = event.modifierFlags;
    const Scancode s = scancodeOf(event.keyCode);
    const KeyMods mods = modsOf(flags);
    if (s == sc::CapsLock) {
        // macOS tells of the light, not the key: once for a press.
        postKey(window, s, true, false, mods);
        postKey(window, s, false, false, mods);
        return;
    }
    for (const Modifier& m : kModifiers) {
        if (m.scancode != s) continue;
        const bool told = (flags & deviceBits(m.either)) != 0;
        const bool down = told ? (flags & m.device) != 0 : (flags & m.either) != 0;
        if (down != g_down[static_cast<size_t>(s)]) postKey(window, s, down, false, mods);
    }
}

// A release nobody told this window of: a menu or a drag had the keyboard.
void releaseStale(uint32_t window, NSEventModifierFlags flags) {
    const KeyMods mods = modsOf(flags);
    for (const Modifier& m : kModifiers)
        if (!(flags & m.either)) postKey(window, m.scancode, false, false, mods);
}

// The text of a key, for a page that takes none yet: it may by the time the
// event is dispatched.
void postTyped(uint32_t window, NSEvent* event) {
    if (event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) return;
    NSString* s = event.characters;
    if (!s.length) return;
    const unichar c = [s characterAtIndex:0];
    // Keys, not text: Return, Backspace, and the arrows and the F keys, which
    // AppKit gives characters of its own.
    if (c < 0x20 || c == 0x7F || (c >= 0xF700 && c <= 0xF8FF)) return;
    Event e{};
    e.kind = Event::Kind::Text;
    e.window = window;
    e.text = utf8(s);
    post(std::move(e));
}

CocoaWindow* g_grab = nullptr;
void* g_hotKeysOff = nullptr;

}  // namespace

Keyboard& keyboard() {
    static CocoaKeyboard k;
    return k;
}

void keyEvent(CocoaWindow& window, NSEvent* event) {
    const uint32_t id = window.windowId();
    if (event.type == NSEventTypeFlagsChanged) {
        flagsChanged(id, event);
        return;
    }
    releaseStale(id, event.modifierFlags);
    const Scancode s = scancodeOf(event.keyCode);
    const KeyMods mods = modsOf(event.modifierFlags);
    if (event.type == NSEventTypeKeyUp) {
        postKey(id, s, false, false, mods);
        return;
    }
    const bool command = (event.modifierFlags & NSEventModifierFlagCommand) != 0;
    if (!window.takesText() || (command && !window.view().hasMarkedText)) {
        postKey(id, s, true, event.isARepeat, mods);
        postTyped(id, event);
        return;
    }
    // The input method looks at it first. A key it takes for a composition is
    // not the page's; one it leaves (a command) is, after any text it ended.
    [window.view() takeKey:event
                  leftOver:^{ postKey(id, s, true, event.isARepeat, mods); }];
}

bool menusTakeKey(CocoaWindow& window, NSEvent* event) {
    (void)event;
    return g_grab != &window;
}

void releaseKeys(uint32_t windowId) {
    for (size_t s = 0; s < g_down.size(); ++s) postKey(windowId, static_cast<Scancode>(s), false, false, kmod::None);
}

// --- The grab ---
//
// The menus' shortcuts are kept from AppKit (menusTakeKey). The system's own
// (Command+Tab, Mission Control) are turned off while the window has the
// keyboard, which macOS allows a program with the Accessibility permission.

void applyGrab() {
    const bool on = g_grab && g_grab->isFocused();
    if (on == (g_hotKeysOff != nullptr)) return;
    if (on) {
        g_hotKeysOff = PushSymbolicHotKeyMode(kHIHotKeyModeAllDisabled);
    } else {
        PopSymbolicHotKeyMode(g_hotKeysOff);
        g_hotKeysOff = nullptr;
    }
}

void setGrabWindow(CocoaWindow* window) {
    g_grab = window;
    applyGrab();
}

CocoaWindow* grabWindow() { return g_grab; }

Scancode scancodeOfVirtualKey(int code) {
    return code < 0 ? Scancode(sc::Unknown) : scancodeOf(static_cast<unsigned short>(code));
}

}  // namespace bro::platform::cocoa
