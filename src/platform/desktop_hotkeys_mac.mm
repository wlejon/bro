// Global hotkeys on macOS: Carbon's RegisterEventHotKey, which needs no
// permission from the user. A chord that fires is the app's alone: the
// window in front does not see it, this app's own included.
#include "platform/cocoa/cocoa_backend.h"
#include "platform/desktop_hotkeys_internal.h"

#import <Carbon/Carbon.h>

#include <map>

namespace bro::platform::desktop::hotkeys_native {

namespace {

constexpr OSType kSignature = 'bro ';
std::map<uint32_t, EventHotKeyRef> g_keys;  // main thread

OSStatus pressed(EventHandlerCallRef, EventRef event, void*) {
    EventHotKeyID key{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof key, nullptr, &key) != noErr ||
        key.signature != kSignature)
        return eventNotHandledErr;
    queueHotkeyTask([id = key.id] { simulateGlobalHotkeyId(id); });
    cocoa::wakeWait();
    return noErr;
}

/// The virtual key code of the key with this name on the active layout, or -1.
int codeOf(const std::string& key) {
    // The volume and media keys are not keys to the system: no chord of them comes.
    if (key.starts_with("volume") || key.starts_with("media")) return -1;
    for (int code = 0; code < 128; ++code)
        if (const Scancode s = cocoa::scancodeOfVirtualKey(code); s != sc::Unknown)
            if (keyNameOfKeycode(keyboard().eventKeycode(s)) == key) return code;
    return -1;
}

}  // namespace

bool add(uint32_t id, uint32_t mods, const std::string& key) {
    const int code = key.empty() ? -1 : codeOf(key);
    if (code < 0) return false;
    cocoa::setupApplication();
    static const bool listening = [] {
        const EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed};
        return InstallApplicationEventHandler(&pressed, 1, &type, nullptr, nullptr) == noErr;
    }();
    if (!listening) return false;
    UInt32 held = 0;
    if (mods & hotkey_mod::Ctrl) held |= controlKey;
    if (mods & hotkey_mod::Alt) held |= optionKey;
    if (mods & hotkey_mod::Shift) held |= shiftKey;
    if (mods & hotkey_mod::Meta) held |= cmdKey;
    EventHotKeyRef ref = nullptr;
    if (RegisterEventHotKey(static_cast<UInt32>(code), held, EventHotKeyID{kSignature, id}, GetApplicationEventTarget(), 0,
                            &ref) != noErr)
        return false;
    g_keys[id] = ref;
    return true;
}

void remove(uint32_t id) {
    const auto it = g_keys.find(id);
    if (it == g_keys.end()) return;
    UnregisterEventHotKey(it->second);
    g_keys.erase(it);
}

}  // namespace bro::platform::desktop::hotkeys_native
